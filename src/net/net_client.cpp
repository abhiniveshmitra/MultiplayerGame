#include "net_client.h"
#include <iostream>
#include <cstring>
#include <stdexcept>

namespace maze::net {

NetClient::NetClient() {
    if (enet_initialize() != 0) {
        throw std::runtime_error("Failed to initialize ENet");
    }

    client_ = enet_host_create(
        nullptr,  // No binding address (client)
        1,        // 1 outgoing connection
        2,        // 2 channels
        0, 0      // No bandwidth limits
    );

    if (!client_) {
        enet_deinitialize();
        throw std::runtime_error("Failed to create ENet client host");
    }
}

NetClient::~NetClient() {
    stop();
    if (client_) {
        enet_host_destroy(client_);
    }
    enet_deinitialize();
}

bool NetClient::connect(const std::string& host, uint16_t port, uint32_t timeout_ms) {
    ENetAddress address;
    enet_address_set_host(&address, host.c_str());
    address.port = port;

    server_peer_ = enet_host_connect(client_, &address, 2, 0);
    if (!server_peer_) {
        std::cerr << "[NET] Failed to initiate connection" << std::endl;
        return false;
    }

    // Wait for connection
    ENetEvent event;
    if (enet_host_service(client_, &event, timeout_ms) > 0 &&
        event.type == ENET_EVENT_TYPE_CONNECT) {
        connected_ = true;
        std::cout << "[NET] Connected to " << host << ":" << port << std::endl;
        return true;
    }

    enet_peer_reset(server_peer_);
    server_peer_ = nullptr;
    std::cerr << "[NET] Connection timed out" << std::endl;
    return false;
}

void NetClient::start() {
    running_ = true;
    recv_thread_ = std::thread(&NetClient::receive_loop, this);
}

void NetClient::stop() {
    running_ = false;
    if (recv_thread_.joinable()) {
        recv_thread_.join();
    }
    if (server_peer_ && connected_) {
        enet_peer_disconnect(server_peer_, 0);

        // Allow disconnect to complete
        ENetEvent event;
        bool disconnected = false;
        for (int i = 0; i < 10 && !disconnected; ++i) {
            if (enet_host_service(client_, &event, 100) > 0) {
                if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                    disconnected = true;
                } else if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                    enet_packet_destroy(event.packet);
                }
            }
        }
        if (!disconnected) {
            enet_peer_reset(server_peer_);
        }
        connected_ = false;
    }
}

void NetClient::send(const uint8_t* data, std::size_t len, bool reliable) {
    if (!server_peer_ || !connected_) return;

    ENetPacket* packet = enet_packet_create(
        data, len,
        reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNSEQUENCED
    );

    enet_peer_send(server_peer_, reliable ? 0 : 1, packet);
    enet_host_flush(client_);
}

std::optional<NetEvent> NetClient::poll_event() {
    return event_queue_.try_pop();
}

bool NetClient::is_connected() const {
    return connected_.load(std::memory_order_relaxed);
}

void NetClient::receive_loop() {
    ENetEvent event;

    while (running_.load(std::memory_order_relaxed)) {
        int result = enet_host_service(client_, &event, 1);

        if (result > 0) {
            switch (event.type) {
                case ENET_EVENT_TYPE_RECEIVE: {
                    if (event.packet && event.packet->dataLength >= sizeof(proto::MsgHeader)) {
                        const auto* header = proto::parse_header(
                            event.packet->data, event.packet->dataLength);

                        if (header) {
                            NetEvent net_evt(
                                header->type,
                                event.packet->data,
                                event.packet->dataLength
                            );
                            event_queue_.try_push(std::move(net_evt));
                        }
                    }
                    if (event.packet) {
                        enet_packet_destroy(event.packet);
                    }
                    break;
                }
                case ENET_EVENT_TYPE_DISCONNECT:
                    connected_ = false;
                    std::cout << "[NET] Disconnected from server" << std::endl;
                    running_ = false;
                    break;
                default:
                    break;
            }
        }
    }
}

} // namespace maze::net
