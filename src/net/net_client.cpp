#include "net_client.h"

#include <iostream>
#include <stdexcept>

#include "core/clock.h"
#include "core/cpu_hint.h"
#include "net/enet_alloc.h"

namespace maze::net {

void ENET_CALLBACK NetClient::release_packet_buffer(ENetPacket* pkt) {
    if (!pkt || !pkt->userData) return;
    auto* buf = static_cast<PooledBuffer*>(pkt->userData);
    auto* self = buf->owner;
    if (self && self->free_top_ < PKT_POOL_SLOTS) {
        self->free_stack_[self->free_top_++] = buf->index;
    }
    pkt->userData = nullptr;
}

NetClient::NetClient(int socket_buf_kb) {
    if (!enet_slab_init()) {
        throw std::runtime_error("Failed to initialize ENet with slab allocator");
    }

    for (std::size_t i = 0; i < PKT_POOL_SLOTS; ++i) {
        pkt_pool_[i].owner = this;
        pkt_pool_[i].index = static_cast<uint32_t>(i);
        free_stack_[i] = static_cast<uint32_t>(PKT_POOL_SLOTS - 1 - i);
    }
    free_top_ = PKT_POOL_SLOTS;

    client_ = enet_host_create(nullptr, 1, 2, 0, 0);
    if (!client_) {
        enet_deinitialize();
        throw std::runtime_error("Failed to create ENet client host");
    }

    if (socket_buf_kb > 0) {
        const int bytes = socket_buf_kb * 1024;
        (void)enet_socket_set_option(client_->socket, ENET_SOCKOPT_RCVBUF, bytes);
        (void)enet_socket_set_option(client_->socket, ENET_SOCKOPT_SNDBUF, bytes);
    }
}

NetClient::~NetClient() {
    stop();
    if (client_) {
        enet_host_destroy(client_);
        client_ = nullptr;
    }
    enet_deinitialize();
}

ENetPacket* NetClient::create_pooled_packet(const uint8_t* src, std::size_t len,
                                            enet_uint32 flags) {
    if (len <= sizeof(PooledBuffer::data) && free_top_ > 0) {
        const uint32_t idx = free_stack_[--free_top_];
        PooledBuffer* buf = &pkt_pool_[idx];
        std::memcpy(buf->data, src, len);
        ENetPacket* pkt = enet_packet_create(
            buf->data, len, flags | ENET_PACKET_FLAG_NO_ALLOCATE);
        if (!pkt) {
            free_stack_[free_top_++] = idx;
            return nullptr;
        }
        pkt->userData = buf;
        pkt->freeCallback = release_packet_buffer;
        return pkt;
    }
    return enet_packet_create(src, len, flags);
}

void NetClient::set_wakeup_callback(std::function<void()> cb) {
    wakeup_cb_ = std::move(cb);
}

bool NetClient::connect(const std::string& host, uint16_t port, uint32_t timeout_ms) {
    ENetAddress address{};
    if (enet_address_set_host(&address, host.c_str()) != 0) {
        std::cerr << "[NET] Could not resolve host: " << host << '\n';
        return false;
    }
    address.port = port;

    server_peer_ = enet_host_connect(client_, &address, 2, 0);
    if (!server_peer_) {
        std::cerr << "[NET] Failed to initiate connection\n";
        return false;
    }

    ENetEvent event{};
    if (enet_host_service(client_, &event, timeout_ms) > 0 &&
        event.type == ENET_EVENT_TYPE_CONNECT) {
        enet_peer_timeout(server_peer_, 0, 5000, 15000);
        connected_.store(true, std::memory_order_release);
        return true;
    }

    enet_peer_reset(server_peer_);
    server_peer_ = nullptr;
    std::cerr << "[NET] Connection timed out\n";
    return false;
}

void NetClient::start() {
    if (running_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    recv_thread_ = std::thread(&NetClient::receive_loop, this);
}

void NetClient::stop() {
    running_.store(false, std::memory_order_release);
    if (recv_thread_.joinable()) {
        recv_thread_.join();
    }
    if (server_peer_ && connected_.load(std::memory_order_relaxed)) {
        enet_peer_disconnect(server_peer_, 0);
        ENetEvent event{};
        bool done = false;
        for (int i = 0; i < 8 && !done; ++i) {
            if (enet_host_service(client_, &event, 50) > 0) {
                if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                    done = true;
                } else if (event.type == ENET_EVENT_TYPE_RECEIVE && event.packet) {
                    enet_packet_destroy(event.packet);
                }
            }
        }
        if (!done) {
            enet_peer_reset(server_peer_);
        }
        server_peer_ = nullptr;
        connected_.store(false, std::memory_order_release);
    }
}

bool NetClient::send(const uint8_t* data, std::size_t len, bool reliable) noexcept {
    if (!data || len == 0 || len > sizeof(OutboundClientMsg::data)) {
        return false;
    }
    if (!connected_.load(std::memory_order_relaxed)) {
        return false;
    }

    OutboundClientMsg msg;
    msg.reliable = reliable;
    msg.len = static_cast<uint16_t>(len);
    std::memcpy(msg.data, data, len);
    return outbound_q_.try_push(msg);
}

bool NetClient::poll_control(ControlEvent& out) noexcept {
    return control_q_.try_pop(out);
}

bool NetClient::load_latest_snapshot(uint32_t& last_seq, ClientSnapshot& out) const noexcept {
    return snapshot_lock_.try_load_if_newer(last_seq, out);
}

void NetClient::drain_outbound() {
    if (!server_peer_) return;

    OutboundClientMsg msg;
    bool sent_any = false;
    while (outbound_q_.try_pop(msg)) {
        ENetPacket* pkt = create_pooled_packet(
            msg.data, msg.len,
            msg.reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNSEQUENCED);
        if (pkt && enet_peer_send(server_peer_, msg.reliable ? 0 : 1, pkt) == 0) {
            sent_any = true;
        } else if (pkt) {
            enet_packet_destroy(pkt);
        }
    }

    if (sent_any) {
        enet_host_flush(client_);
    }
}

void NetClient::notify_ui() {
    if (!wakeup_cb_) return;
    const uint64_t now = core::HighResClock::now_us();
    if (now - last_wakeup_us_ >= 4000) {
        last_wakeup_us_ = now;
        wakeup_cb_();
    }
}

void NetClient::handle_receive(ENetEvent& event) {
    if (!event.packet) return;

    const auto* data = event.packet->data;
    const std::size_t len = event.packet->dataLength;
    const auto* header = proto::parse_header(data, len);

    if (header) {
        switch (header->type) {
            case proto::MsgType::StateSnap: {
                const auto* snap = proto::parse_payload_strict<proto::StateSnapHeader>(data, len);
                if (snap) {
                    const std::size_t expected =
                        sizeof(proto::StateSnapHeader) +
                        static_cast<std::size_t>(snap->player_count) * sizeof(proto::PlayerState);
                    if (snap->player_count <= proto::MAX_PLAYERS && header->payload_len == expected) {
                        ClientSnapshot cs{};
                        cs.header = *snap;
                        const std::size_t offset =
                            sizeof(proto::MsgHeader) + sizeof(proto::StateSnapHeader);
                        if (snap->player_count > 0) {
                            std::memcpy(cs.players, data + offset,
                                        static_cast<std::size_t>(snap->player_count) *
                                            sizeof(proto::PlayerState));
                        }
                        snapshot_lock_.store(cs);
                        notify_ui();
                    }
                }
                break;
            }
            case proto::MsgType::Welcome:
            case proto::MsgType::GameOver:
            case proto::MsgType::Kick: {
                if (len <= proto::MAX_PACKET_BYTES &&
                    static_cast<std::size_t>(header->payload_len) == len - sizeof(proto::MsgHeader)) {
                    ControlEvent evt{};
                    evt.len = static_cast<uint16_t>(len);
                    std::memcpy(evt.data, data, len);
                    if (header->type == proto::MsgType::Welcome) {
                        evt.kind = ControlEvent::Kind::Welcome;
                    } else if (header->type == proto::MsgType::GameOver) {
                        evt.kind = ControlEvent::Kind::GameOver;
                    } else {
                        evt.kind = ControlEvent::Kind::Kick;
                    }
                    (void)control_q_.try_push(evt);
                    if (wakeup_cb_) {
                        last_wakeup_us_ = core::HighResClock::now_us();
                        wakeup_cb_();
                    }
                }
                break;
            }
            default:
                break;
        }
    }

    enet_packet_destroy(event.packet);
}

void NetClient::receive_loop() {
    ENetEvent event{};
    uint64_t last_activity_us = core::HighResClock::now_us();
    constexpr uint64_t HOT_SPIN_WINDOW_US = 500;

    while (running_.load(std::memory_order_acquire)) {
        if (!outbound_q_.empty()) {
            drain_outbound();
            last_activity_us = core::HighResClock::now_us();
        }

        const uint64_t now_us = core::HighResClock::now_us();
        const bool spin_hot = (now_us - last_activity_us) < HOT_SPIN_WINDOW_US;
        const int result = enet_host_service(client_, &event, spin_hot ? 0 : 1);

        if (result > 0) {
            last_activity_us = core::HighResClock::now_us();
            if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                handle_receive(event);
            } else if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                connected_.store(false, std::memory_order_release);
                ControlEvent evt{};
                evt.kind = ControlEvent::Kind::Disconnected;
                (void)control_q_.try_push(evt);
                if (wakeup_cb_) wakeup_cb_();
                running_.store(false, std::memory_order_release);
                break;
            }
            while (enet_host_service(client_, &event, 0) > 0) {
                if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                    handle_receive(event);
                } else if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                    connected_.store(false, std::memory_order_release);
                    ControlEvent evt{};
                    evt.kind = ControlEvent::Kind::Disconnected;
                    (void)control_q_.try_push(evt);
                    if (wakeup_cb_) wakeup_cb_();
                    running_.store(false, std::memory_order_release);
                    break;
                }
            }
        } else if (spin_hot) {
            core::cpu_pause();
        }
    }
}

} // namespace maze::net
