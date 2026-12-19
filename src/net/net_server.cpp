#include "net_server.h"

#include <iostream>
#include <stdexcept>

#include "core/clock.h"
#include "core/cpu_hint.h"

namespace maze::net {

NetServer::NetServer(uint16_t port, bool busy_poll)
    : port_(port), busy_poll_(busy_poll) {
    if (enet_initialize() != 0) {
        throw std::runtime_error("Failed to initialize ENet");
    }

    ENetAddress address{};
    address.host = ENET_HOST_ANY;
    address.port = port;

    host_ = enet_host_create(&address, MAX_PEERS, 2, 0, 0);
    if (!host_) {
        enet_deinitialize();
        throw std::runtime_error("Failed to create ENet host on port " + std::to_string(port));
    }

    peers_.fill(nullptr);
    sessions_.fill(0);
    std::cout << "[NET] Server bound on UDP port " << port
              << " (max peers: " << MAX_PEERS
              << ", mode: " << (busy_poll_ ? "busy-poll" : "adaptive-poll") << ")\n";
}

NetServer::~NetServer() {
    stop();
    if (host_) {
        enet_host_destroy(host_);
        host_ = nullptr;
    }
    enet_deinitialize();
}

void NetServer::set_maze_bytes(const uint8_t* data, std::size_t len) {
    maze_bytes_.assign(data, data + len);
}

void NetServer::start() {
    if (running_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    net_thread_ = std::thread(&NetServer::network_loop, this);
}

void NetServer::stop() {
    running_.store(false, std::memory_order_release);
    if (net_thread_.joinable()) {
        net_thread_.join();
    }
}

bool NetServer::poll_command(NetCommand& out) noexcept {
    return inbound_q_.try_pop(out);
}

void NetServer::publish_snapshot(const WorldSnapshot& snap) noexcept {
    snapshot_lock_.store(snap);
}

bool NetServer::send_welcome(uint16_t slot, uint32_t session_id,
                             const proto::WelcomeMsg& msg) noexcept {
    OutboundCmd cmd;
    cmd.kind = OutboundCmd::Kind::SendWelcome;
    cmd.slot = slot;
    cmd.session_id = session_id;
    std::memcpy(cmd.payload, &msg, sizeof(msg));
    return outbound_q_.try_push(cmd);
}

bool NetServer::send_kick(uint16_t slot, uint32_t session_id,
                          const proto::KickMsg& msg) noexcept {
    OutboundCmd cmd;
    cmd.kind = OutboundCmd::Kind::SendKick;
    cmd.slot = slot;
    cmd.session_id = session_id;
    std::memcpy(cmd.payload, &msg, sizeof(msg));
    return outbound_q_.try_push(cmd);
}

bool NetServer::broadcast_game_over(const proto::GameOverMsg& msg) noexcept {
    OutboundCmd cmd;
    cmd.kind = OutboundCmd::Kind::BroadcastGameOver;
    std::memcpy(cmd.payload, &msg, sizeof(msg));
    return outbound_q_.try_push(cmd);
}

bool NetServer::disconnect_slot(uint16_t slot, uint32_t session_id) noexcept {
    OutboundCmd cmd;
    cmd.kind = OutboundCmd::Kind::DisconnectSlot;
    cmd.slot = slot;
    cmd.session_id = session_id;
    return outbound_q_.try_push(cmd);
}

int NetServer::allocate_slot() const noexcept {
    for (std::size_t i = 0; i < MAX_PEERS; ++i) {
        if (peers_[i] == nullptr) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void NetServer::drain_outbound() {
    OutboundCmd cmd;
    bool sent_any = false;

    while (outbound_q_.try_pop(cmd)) {
        switch (cmd.kind) {
            case OutboundCmd::Kind::SendWelcome: {
                if (cmd.slot >= MAX_PEERS || peers_[cmd.slot] == nullptr ||
                    sessions_[cmd.slot] != cmd.session_id) {
                    break;
                }
                const auto* welcome = reinterpret_cast<const proto::WelcomeMsg*>(cmd.payload);
                if (sizeof(proto::MsgHeader) + sizeof(proto::WelcomeMsg) + maze_bytes_.size() >
                    send_buffer_.size()) {
                    break;
                }
                const std::size_t len = proto::serialize_with_tail(
                    send_buffer_.data(), proto::MsgType::Welcome,
                    welcome, sizeof(proto::WelcomeMsg),
                    maze_bytes_.data(), maze_bytes_.size());
                ENetPacket* pkt = enet_packet_create(
                    send_buffer_.data(), len, ENET_PACKET_FLAG_RELIABLE);
                if (pkt && enet_peer_send(peers_[cmd.slot], 0, pkt) == 0) {
                    packets_out_.fetch_add(1, std::memory_order_relaxed);
                    sent_any = true;
                } else if (pkt) {
                    enet_packet_destroy(pkt);
                }
                break;
            }
            case OutboundCmd::Kind::SendKick: {
                if (cmd.slot >= MAX_PEERS || peers_[cmd.slot] == nullptr ||
                    sessions_[cmd.slot] != cmd.session_id) {
                    break;
                }
                const auto* kick = reinterpret_cast<const proto::KickMsg*>(cmd.payload);
                const std::size_t len = proto::serialize(
                    send_buffer_.data(), proto::MsgType::Kick, *kick);
                ENetPacket* pkt = enet_packet_create(
                    send_buffer_.data(), len, ENET_PACKET_FLAG_RELIABLE);
                if (pkt && enet_peer_send(peers_[cmd.slot], 0, pkt) == 0) {
                    packets_out_.fetch_add(1, std::memory_order_relaxed);
                    sent_any = true;
                } else if (pkt) {
                    enet_packet_destroy(pkt);
                }
                enet_peer_disconnect_later(peers_[cmd.slot], 0);
                break;
            }
            case OutboundCmd::Kind::BroadcastGameOver: {
                const auto* msg = reinterpret_cast<const proto::GameOverMsg*>(cmd.payload);
                const std::size_t len = proto::serialize(
                    send_buffer_.data(), proto::MsgType::GameOver, *msg);
                ENetPacket* pkt = enet_packet_create(
                    send_buffer_.data(), len, ENET_PACKET_FLAG_RELIABLE);
                if (pkt) {
                    enet_host_broadcast(host_, 0, pkt);
                    packets_out_.fetch_add(1, std::memory_order_relaxed);
                    sent_any = true;
                }
                break;
            }
            case OutboundCmd::Kind::DisconnectSlot: {
                if (cmd.slot >= MAX_PEERS || peers_[cmd.slot] == nullptr ||
                    sessions_[cmd.slot] != cmd.session_id) {
                    break;
                }
                enet_peer_disconnect_later(peers_[cmd.slot], 0);
                sent_any = true;
                break;
            }
        }
    }

    if (sent_any) {
        enet_host_flush(host_);
    }
}

void NetServer::broadcast_latest_snapshot(uint32_t& last_seq, WorldSnapshot& scratch) {
    if (!snapshot_lock_.try_load_if_newer(last_seq, scratch)) {
        return;
    }
    if (client_count_.load(std::memory_order_relaxed) == 0) {
        return;
    }

    const std::size_t player_bytes =
        static_cast<std::size_t>(scratch.header.player_count) * sizeof(proto::PlayerState);
    if (sizeof(proto::MsgHeader) + sizeof(proto::StateSnapHeader) + player_bytes >
        send_buffer_.size()) {
        return;
    }

    const std::size_t len = proto::serialize_with_tail(
        send_buffer_.data(), proto::MsgType::StateSnap,
        &scratch.header, sizeof(proto::StateSnapHeader),
        scratch.players, player_bytes);

    ENetPacket* pkt = enet_packet_create(
        send_buffer_.data(), len, ENET_PACKET_FLAG_UNSEQUENCED);
    if (pkt) {
        enet_host_broadcast(host_, 1, pkt);
        enet_host_flush(host_);
        packets_out_.fetch_add(1, std::memory_order_relaxed);
    }
}

void NetServer::network_loop() {
    ENetEvent event{};
    WorldSnapshot snap_scratch{};
    uint32_t last_snap_seq = snapshot_lock_.sequence();
    uint64_t last_activity_us = core::HighResClock::now_us();
    constexpr uint64_t HOT_SPIN_WINDOW_US = 250;

    while (running_.load(std::memory_order_acquire)) {
        drain_outbound();
        broadcast_latest_snapshot(last_snap_seq, snap_scratch);

        const bool has_clients = (client_count_.load(std::memory_order_relaxed) > 0);
        const uint64_t now_us = core::HighResClock::now_us();
        const bool spin_hot = busy_poll_ || (has_clients && (now_us - last_activity_us) < HOT_SPIN_WINDOW_US);

        const enet_uint32 wait_ms = spin_hot ? 0 : 1;
        int result = enet_host_service(host_, &event, wait_ms);
        if (result > 0) {
            last_activity_us = core::HighResClock::now_us();
            handle_event(event);
            while (enet_host_service(host_, &event, 0) > 0) {
                handle_event(event);
            }
        } else if (spin_hot) {
            core::cpu_pause();
        }
    }

    // Drain any final reliable messages (e.g. GameOver) and flush before exit.
    drain_outbound();
    for (int i = 0; i < 20; ++i) {
        enet_host_flush(host_);
        if (enet_host_service(host_, &event, 5) > 0) {
            if (event.type == ENET_EVENT_TYPE_RECEIVE && event.packet) {
                enet_packet_destroy(event.packet);
            }
        }
    }
}

void NetServer::handle_event(ENetEvent& event) {
    switch (event.type) {
        case ENET_EVENT_TYPE_CONNECT:
            handle_connect(event);
            break;
        case ENET_EVENT_TYPE_RECEIVE:
            handle_receive(event);
            break;
        case ENET_EVENT_TYPE_DISCONNECT:
            handle_disconnect(event);
            break;
        default:
            break;
    }
}

void NetServer::handle_connect(ENetEvent& event) {
    const int slot = allocate_slot();
    if (slot < 0) {
        enet_peer_disconnect_now(event.peer, 0);
        return;
    }

    uint32_t session_id = next_session_id_++;
    if (session_id == 0) session_id = next_session_id_++;

    peers_[slot] = event.peer;
    sessions_[slot] = session_id;
    // Store dense slot index (0..MAX_PEERS-1) in peer user data
    event.peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(slot));

    // Aggressive timeout tuned for responsive disconnect detection
    enet_peer_timeout(event.peer, 0, 5000, 15000);
    client_count_.fetch_add(1, std::memory_order_relaxed);
}

void NetServer::handle_receive(ENetEvent& event) {
    if (!event.packet) return;

    packets_in_.fetch_add(1, std::memory_order_relaxed);
    const auto slot = static_cast<uint16_t>(reinterpret_cast<uintptr_t>(event.peer->data));
    if (slot >= MAX_PEERS || peers_[slot] != event.peer) {
        enet_packet_destroy(event.packet);
        return;
    }

    const auto* header = proto::parse_header(event.packet->data, event.packet->dataLength);
    if (!header) {
        enet_packet_destroy(event.packet);
        return;
    }

    NetCommand cmd;
    cmd.slot = slot;
    cmd.session_id = sessions_[slot];
    bool valid = false;

    switch (header->type) {
        case proto::MsgType::Join: {
            const auto* join = proto::parse_payload<proto::JoinMsg>(
                event.packet->data, event.packet->dataLength);
            if (join) {
                cmd.kind = NetCommand::Kind::Join;
                cmd.join() = *join;
                valid = true;
            }
            break;
        }
        case proto::MsgType::Move: {
            const auto* move = proto::parse_payload<proto::MoveMsg>(
                event.packet->data, event.packet->dataLength);
            if (move) {
                cmd.kind = NetCommand::Kind::Move;
                cmd.move() = *move;
                valid = true;
            }
            break;
        }
        default:
            break;
    }

    if (valid) {
        (void)inbound_q_.try_push(cmd);
    }

    enet_packet_destroy(event.packet);
}

void NetServer::handle_disconnect(ENetEvent& event) {
    if (!event.peer->data && peers_[0] != event.peer) {
        return;  // Rejected peer that never received a slot
    }

    const auto slot = static_cast<uint16_t>(reinterpret_cast<uintptr_t>(event.peer->data));
    if (slot >= MAX_PEERS || peers_[slot] != event.peer) {
        return;
    }

    const uint32_t old_session = sessions_[slot];
    peers_[slot] = nullptr;
    sessions_[slot] = 0;
    event.peer->data = nullptr;
    client_count_.fetch_sub(1, std::memory_order_relaxed);

    NetCommand cmd;
    cmd.kind = NetCommand::Kind::Disconnect;
    cmd.slot = slot;
    cmd.session_id = old_session;
    (void)inbound_q_.try_push(cmd);
}

} // namespace maze::net
