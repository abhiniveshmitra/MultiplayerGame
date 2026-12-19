#include "net_server.h"
#include <iostream>
#include <cstring>
#include <stdexcept>

namespace maze::net {

NetServer::NetServer(uint16_t port, std::size_t max_clients)
    : port_(port), max_clients_(max_clients) {

    if (enet_initialize() != 0) {
        throw std::runtime_error("Failed to initialize ENet");
    }

    ENetAddress address;
    address.host = ENET_HOST_ANY;
    address.port = port;

    host_ = enet_host_create(&address,
                              static_cast<size_t>(max_clients),
                              2,    // 2 channels: 0=reliable, 1=unreliable
                              0,    // No incoming bandwidth limit
                              0);   // No outgoing bandwidth limit

    if (!host_) {
        enet_deinitialize();
        throw std::runtime_error("Failed to create ENet host on port " + std::to_string(port));
    }

    std::cout << "[NET] Server initialized on port " << port << std::endl;
}

NetServer::~NetServer() {
    stop();
    if (host_) {
        enet_host_destroy(host_);
    }
    enet_deinitialize();
}

void NetServer::start() {
    running_ = true;
    net_thread_ = std::thread(&NetServer::network_loop, this);
    std::cout << "[NET] Network thread started" << std::endl;
}

void NetServer::stop() {
    running_ = false;
    if (net_thread_.joinable()) {
        net_thread_.join();
    }
}

std::optional<NetCommand> NetServer::poll_command() {
    return command_queue_.try_pop();
}

void NetServer::send_to(uint32_t peer_id, const uint8_t* data, std::size_t len, bool reliable) {
    std::lock_guard<std::mutex> lock(peers_mutex_);
    auto it = peers_.find(peer_id);
    if (it == peers_.end()) return;

    ENetPacket* packet = enet_packet_create(
        data, len,
        reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNSEQUENCED
    );

    enet_peer_send(it->second, reliable ? 0 : 1, packet);
}

void NetServer::broadcast(const uint8_t* data, std::size_t len, bool reliable) {
    std::lock_guard<std::mutex> lock(peers_mutex_);

    ENetPacket* packet = enet_packet_create(
        data, len,
        reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNSEQUENCED
    );

    enet_host_broadcast(host_, reliable ? 0 : 1, packet);
}

void NetServer::disconnect_peer(uint32_t peer_id) {
    std::lock_guard<std::mutex> lock(peers_mutex_);
    auto it = peers_.find(peer_id);
    if (it != peers_.end()) {
        enet_peer_disconnect(it->second, 0);
    }
}

std::size_t NetServer::client_count() const {
    return client_count_.load(std::memory_order_relaxed);
}

void NetServer::network_loop() {
    ENetEvent event;

    while (running_.load(std::memory_order_relaxed)) {
        // Service ENet with 1ms timeout — low latency polling
        int result = enet_host_service(host_, &event, 1);

        if (result > 0) {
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

        // Flush any pending sends
        enet_host_flush(host_);
    }
}

void NetServer::handle_connect(ENetEvent& event) {
    uint32_t id = peer_to_id(event.peer);

    {
        std::lock_guard<std::mutex> lock(peers_mutex_);
        peers_[id] = event.peer;
    }

    // Store the peer ID in ENet's user data for quick lookup on disconnect
    event.peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(id));

    client_count_.fetch_add(1, std::memory_order_relaxed);

    std::cout << "[NET] Peer connected: " << id
              << " (total: " << client_count() << ")" << std::endl;
}

void NetServer::handle_receive(ENetEvent& event) {
    if (!event.packet || event.packet->dataLength < sizeof(proto::MsgHeader)) {
        if (event.packet) enet_packet_destroy(event.packet);
        return;
    }

    const auto* header = proto::parse_header(event.packet->data, event.packet->dataLength);
    if (!header) {
        enet_packet_destroy(event.packet);
        return;
    }

    uint32_t peer_id = peer_to_id(event.peer);
    NetCommand cmd;
    cmd.type = header->type;
    cmd.peer_id = peer_id;

    switch (header->type) {
        case proto::MsgType::Join: {
            const auto* join = proto::parse_payload<proto::JoinMsg>(
                event.packet->data, event.packet->dataLength);
            if (join) {
                cmd.join() = *join;
            }
            break;
        }
        case proto::MsgType::Move: {
            const auto* move = proto::parse_payload<proto::MoveMsg>(
                event.packet->data, event.packet->dataLength);
            if (move) {
                cmd.move() = *move;
                cmd.player_id = move->player_id;
            }
            break;
        }
        default:
            break;
    }

    // Push to lock-free queue — game loop will consume
    command_queue_.push(std::move(cmd));

    enet_packet_destroy(event.packet);
}

void NetServer::handle_disconnect(ENetEvent& event) {
    uint32_t id = static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(event.peer->data));

    {
        std::lock_guard<std::mutex> lock(peers_mutex_);
        peers_.erase(id);
    }

    client_count_.fetch_sub(1, std::memory_order_relaxed);

    // Push a disconnect command as a Kick with the peer ID
    NetCommand cmd;
    cmd.type = proto::MsgType::Kick;
    cmd.peer_id = id;
    cmd.join().set_name("disconnected");
    command_queue_.push(std::move(cmd));

    std::cout << "[NET] Peer disconnected: " << id
              << " (total: " << client_count() << ")" << std::endl;
}

} // namespace maze::net
