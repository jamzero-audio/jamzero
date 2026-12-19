#pragma once

// The few places where Winsock differs from BSD sockets (POSIX, or lwIP on the ESP32-P4); the calls that are the same are used as they are

#if defined(_WIN32)
#include "jamzero/windows_api.hpp"

#include <mstcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#endif

#include <cstddef>
#include <string>

namespace jamzero::network {

#if defined(_WIN32)

using SocketHandle = SOCKET;
constexpr SocketHandle kNoSocket = INVALID_SOCKET;
constexpr int kSendFlags = 0;

// Starts Winsock once for the process (it stays started until the process ends); false when it cannot
inline bool startSockets() noexcept {
    static const bool ok = [] {
        WSADATA data;
        return ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ok;
}

inline void closeSocket(SocketHandle s) noexcept { ::closesocket(s); }

// Makes the calls on a socket return at once
inline bool setNonBlocking(SocketHandle s) noexcept {
    u_long on = 1;
    return ::ioctlsocket(s, FIONBIO, &on) == 0;
}

// poll(): the number of sockets with an event, 0 on timeout, negative on an error
inline int pollSockets(pollfd* fds, size_t count, int timeoutMs) noexcept {
    return ::WSAPoll(fds, static_cast<ULONG>(count), timeoutMs);
}

// The error of the last socket call on this thread
inline int lastSocketError() noexcept { return ::WSAGetLastError(); }
inline bool errorIsRetry(int error) noexcept { return error == WSAEWOULDBLOCK || error == WSAEINTR; }
inline bool errorIsConnecting(int error) noexcept { return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS; }
inline std::string socketErrorText(int error) { return "Winsock error " + std::to_string(error); }

template <class T>
bool setSocketOption(SocketHandle s, int level, int name, const T& value) noexcept {
    return ::setsockopt(s, level, name, reinterpret_cast<const char*>(&value), static_cast<int>(sizeof(value))) == 0;
}

// The pending error of a socket (how a non-blocking connect ended); 0: none
inline int pendingSocketError(SocketHandle s) noexcept {
    int error = 0;
    int size = sizeof(error);
    if (::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) != 0) return lastSocketError();
    return error;
}

// Bytes sent or received, negative on an error
inline std::ptrdiff_t sendBytes(SocketHandle s, const void* data, size_t size) noexcept {
    return ::send(s, static_cast<const char*>(data), static_cast<int>(size), kSendFlags);
}
inline std::ptrdiff_t receiveBytes(SocketHandle s, void* data, size_t size) noexcept {
    return ::recv(s, static_cast<char*>(data), static_cast<int>(size), 0);
}

// A UDP socket stops reporting the ICMP errors of earlier sends: Windows gives them to the next recvfrom() as a connection
// reset, so a member that left would hide the datagrams of the others
inline void ignoreUdpResets(SocketHandle s) noexcept {
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
    BOOL report = FALSE;
    DWORD returned = 0;
    ::WSAIoctl(s, SIO_UDP_CONNRESET, &report, sizeof(report), nullptr, 0, &returned, nullptr, nullptr);
}

#else

using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

inline bool startSockets() noexcept { return true; }
inline void closeSocket(SocketHandle s) noexcept { ::close(s); }
inline bool setNonBlocking(SocketHandle s) noexcept { return ::fcntl(s, F_SETFL, ::fcntl(s, F_GETFL, 0) | O_NONBLOCK) == 0; }
inline int pollSockets(pollfd* fds, size_t count, int timeoutMs) noexcept { return ::poll(fds, static_cast<nfds_t>(count), timeoutMs); }
inline int lastSocketError() noexcept { return errno; }
inline bool errorIsRetry(int error) noexcept { return error == EAGAIN || error == EWOULDBLOCK || error == EINTR; }
inline bool errorIsConnecting(int error) noexcept { return error == EINPROGRESS; }
inline std::string socketErrorText(int error) { return std::strerror(error); }

template <class T>
bool setSocketOption(SocketHandle s, int level, int name, const T& value) noexcept {
    return ::setsockopt(s, level, name, &value, sizeof(value)) == 0;
}

inline int pendingSocketError(SocketHandle s) noexcept {
    int error = 0;
    socklen_t size = sizeof(error);
    if (::getsockopt(s, SOL_SOCKET, SO_ERROR, &error, &size) != 0) return lastSocketError();
    return error;
}

inline std::ptrdiff_t sendBytes(SocketHandle s, const void* data, size_t size) noexcept { return ::send(s, data, size, kSendFlags); }
inline std::ptrdiff_t receiveBytes(SocketHandle s, void* data, size_t size) noexcept { return ::recv(s, data, size, 0); }
inline void ignoreUdpResets(SocketHandle) noexcept {}

#endif

}  // namespace jamzero::network
