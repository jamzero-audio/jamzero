#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "jamzero/network/packet_transport.hpp"

struct udp_pcb;
struct pbuf;

namespace jamzero::esp {

// The node's UDP port on lwIP's raw API instead of a socket (CONFIG_JAMZERO_RAW_UDP). A socket costs per datagram a message
// to the tcpip task and back (two task switches), a mailbox and a copy at each end; here a send runs udp_sendto under
// lwIP's core lock in the caller's task, and a received datagram is copied by lwIP's receive callback (the emac_rx task
// with LWIP_TCPIP_CORE_LOCKING_INPUT) into a ring the network task reads. The audio task's wake is a task notification of
// the network task (no wake datagram through the loopback interface). Same calls as network::UdpSocket.
class RawUdp final : public network::IPacketTransport {
public:
    static constexpr uint32_t kSlots = 32;
    static constexpr uint32_t kSlotBytes = 1472;  // the largest UDP payload in one Ethernet frame

    RawUdp() = default;
    ~RawUdp() override;
    RawUdp(const RawUdp&) = delete;
    RawUdp& operator=(const RawUdp&) = delete;

    // Binds 0.0.0.0:port; the task that will call receive() is the one notified
    bool open(uint16_t port, std::string* error = nullptr);
    void close();
    bool isOpen() const noexcept { return pcb_.load(std::memory_order_acquire) != nullptr; }
    bool ready() const noexcept override { return isOpen(); }
    uint16_t port() const noexcept { return port_; }
    // The task receive() runs on (notified on a datagram and on wake())
    void setReceiver(TaskHandle_t task) noexcept { receiver_.store(task, std::memory_order_release); }
    // Called before the notification on the audio thread's wake (the network task's wake counter); real-time safe
    void setWake(void (*fn)(void*), void* context) noexcept {
        wakeContext_ = context;
        wakeFn_.store(fn, std::memory_order_release);
    }
    void wake() noexcept override;

    // Takes the oldest datagram; waits up to timeoutMs (one tick at least) for one or for a wake; 0 when none
    uint32_t receive(uint8_t* buffer, uint32_t capacity, network::Endpoint& from, uint32_t timeoutMs) noexcept;
    void sendPacket(const uint8_t* data, uint32_t size, const network::Endpoint& to) noexcept override;

    uint64_t sent() const noexcept { return sent_.load(std::memory_order_relaxed); }
    uint64_t sendNs() const noexcept { return sendNs_.load(std::memory_order_relaxed); }
    uint64_t received() const noexcept { return received_.load(std::memory_order_relaxed); }
    uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }
    uint64_t ringFull() const noexcept { return ringFull_.load(std::memory_order_relaxed); }
    // Time spent in the receive callback (lwIP's input task), since the start
    uint64_t inputNs() const noexcept { return inputNs_.load(std::memory_order_relaxed); }

private:
    struct Slot {
        uint32_t size;
        network::Endpoint from;
        uint8_t bytes[kSlotBytes];
    };
    static void onReceive(void* arg, udp_pcb* pcb, pbuf* p, const void* addr, uint16_t port);
    void push(pbuf* p, const network::Endpoint& from);

    std::atomic<udp_pcb*> pcb_{nullptr};
    uint16_t port_ = 0;
    Slot* ring_ = nullptr;
    std::atomic<uint32_t> head_{0};  // written by lwIP's input task
    std::atomic<uint32_t> tail_{0};  // written by the receiver
    std::atomic<TaskHandle_t> receiver_{nullptr};
    std::atomic<void (*)(void*)> wakeFn_{nullptr};
    void* wakeContext_ = nullptr;
    std::atomic<uint64_t> sent_{0}, sendNs_{0}, received_{0}, dropped_{0}, ringFull_{0}, inputNs_{0};
};

}  // namespace jamzero::esp
