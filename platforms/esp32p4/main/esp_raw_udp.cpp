#include "esp_raw_udp.hpp"

#include "jamzero/network/profiling.hpp"

#include <cstring>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"
#include "lwip/tcpip.h"
#include "lwip/udp.h"

#if !LWIP_TCPIP_CORE_LOCKING
#error "RawUdp calls lwIP from its own tasks: CONFIG_LWIP_TCPIP_CORE_LOCKING"
#endif

namespace jamzero::esp {

RawUdp::~RawUdp() {
    close();
    heap_caps_free(ring_);
}

bool RawUdp::open(uint16_t port, std::string* error) {
    close();
    if (!ring_) {
        // Internal RAM first: both copies (in and out of the ring) run there
        const size_t bytes = sizeof(Slot) * kSlots;
        ring_ = static_cast<Slot*>(heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (!ring_) ring_ = static_cast<Slot*>(heap_caps_malloc(bytes, MALLOC_CAP_8BIT));
        if (!ring_) {
            if (error) *error = "no memory for the receive ring";
            return false;
        }
    }
    head_.store(0, std::memory_order_relaxed);
    tail_.store(0, std::memory_order_relaxed);
    LOCK_TCPIP_CORE();
    udp_pcb* pcb = udp_new_ip_type(IPADDR_TYPE_V4);
    err_t err = pcb ? udp_bind(pcb, IP4_ADDR_ANY, port) : ERR_MEM;
    if (pcb && err == ERR_OK) {
        ip_set_option(pcb, SOF_BROADCAST);  // the room announces go to the broadcast address
        udp_recv(pcb, reinterpret_cast<udp_recv_fn>(&RawUdp::onReceive), this);
        port_ = pcb->local_port;
    } else if (pcb) {
        udp_remove(pcb);
        pcb = nullptr;
    }
    UNLOCK_TCPIP_CORE();
    if (!pcb) {
        if (error) *error = "bind() failed on port " + std::to_string(port);
        return false;
    }
    pcb_.store(pcb, std::memory_order_release);
    return true;
}

void RawUdp::close() {
    udp_pcb* pcb = pcb_.exchange(nullptr, std::memory_order_acq_rel);
    if (!pcb) return;
    LOCK_TCPIP_CORE();
    udp_remove(pcb);
    UNLOCK_TCPIP_CORE();
}

void RawUdp::wake() noexcept {
    if (auto* fn = wakeFn_.load(std::memory_order_acquire)) fn(wakeContext_);
    if (TaskHandle_t t = receiver_.load(std::memory_order_acquire)) xTaskNotifyGive(t);
}

// lwIP's input task, core lock held
void RawUdp::onReceive(void* arg, udp_pcb*, pbuf* p, const void* addr, uint16_t port) {
    auto* self = static_cast<RawUdp*>(arg);
    const auto* ip = static_cast<const ip_addr_t*>(addr);
    self->push(p, IP_IS_V4(ip) ? lwip_ntohl(ip_2_ip4(ip)->addr) : 0, port);
    pbuf_free(p);
}

void RawUdp::push(pbuf* p, uint32_t ipv4, uint16_t port) {
    const int64_t t0 = network::profiling() ? esp_timer_get_time() : 0;
    const uint32_t head = head_.load(std::memory_order_relaxed);
    if (head - tail_.load(std::memory_order_acquire) >= kSlots || p->tot_len > kSlotBytes) {
        ringFull_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    Slot& s = ring_[head % kSlots];
    s.size = pbuf_copy_partial(p, s.bytes, p->tot_len, 0);
    s.from.ipv4 = ipv4;
    s.from.port = port;
    head_.store(head + 1, std::memory_order_release);
    if (TaskHandle_t t = receiver_.load(std::memory_order_acquire)) xTaskNotifyGive(t);
    if (t0 != 0) inputNs_.fetch_add(static_cast<uint64_t>(esp_timer_get_time() - t0) * 1000, std::memory_order_relaxed);
}

uint32_t RawUdp::receive(uint8_t* buffer, uint32_t capacity, network::Endpoint& from, uint32_t timeoutMs) noexcept {
    if (!isOpen()) return 0;
    uint32_t tail = tail_.load(std::memory_order_relaxed);
    if (head_.load(std::memory_order_acquire) == tail) {
        if (timeoutMs == 0) return 0;
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(timeoutMs) > 0 ? pdMS_TO_TICKS(timeoutMs) : 1);
        if (head_.load(std::memory_order_acquire) == tail) return 0;  // a wake, or the time is up
    }
    const Slot& s = ring_[tail % kSlots];
    const uint32_t n = s.size <= capacity ? s.size : capacity;
    std::memcpy(buffer, s.bytes, n);
    from = s.from;
    tail_.store(tail + 1, std::memory_order_release);
    received_.fetch_add(1, std::memory_order_relaxed);
    return n;
}

void RawUdp::sendPacket(const uint8_t* data, uint32_t size, const network::Endpoint& to) noexcept {
    udp_pcb* pcb = pcb_.load(std::memory_order_acquire);
    if (!pcb) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const int64_t t0 = network::profiling() ? esp_timer_get_time() : 0;
    ip_addr_t ip;
    IP_ADDR4(&ip, (to.ipv4 >> 24) & 0xFF, (to.ipv4 >> 16) & 0xFF, (to.ipv4 >> 8) & 0xFF, to.ipv4 & 0xFF);
    err_t err = ERR_MEM;
    LOCK_TCPIP_CORE();
    if (pbuf* p = pbuf_alloc(PBUF_TRANSPORT, static_cast<u16_t>(size), PBUF_RAM)) {
        std::memcpy(p->payload, data, size);
        err = udp_sendto(pcb, p, &ip, to.port);
        pbuf_free(p);
    }
    UNLOCK_TCPIP_CORE();
    if (t0 != 0) sendNs_.fetch_add(static_cast<uint64_t>(esp_timer_get_time() - t0) * 1000, std::memory_order_relaxed);
    (err == ERR_OK ? sent_ : dropped_).fetch_add(1, std::memory_order_relaxed);
}

}  // namespace jamzero::esp
