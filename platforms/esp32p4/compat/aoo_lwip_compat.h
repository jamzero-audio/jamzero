// Forced into AoO's sources on the P4 (see main/CMakeLists.txt): what lwIP lacks or does differently
#pragma once

#include <netdb.h>
#include <sys/socket.h>
#include "lwip/netif.h"
#include "lwip/sockets.h"

#ifndef EAI_SYSTEM
#define EAI_SYSTEM (-11)
#endif

#ifdef __cplusplus
extern "C" {
#endif
// lwIP lacks two resolver symbols that AoO's address helper references (name resolution is unused on the node)
static inline const char* gai_strerror(int) { return "name resolution failed"; }

// AoO finds its local address as the one of a UDP socket connected to 8.8.8.8; lwIP keeps such a socket bound to
// 0.0.0.0 and reports that, so the board told the room server no local address, and a member behind the same router
// (which may not loop back to its public address) could not reach it. An unbound IPv4 address reads as the default
// interface's address here instead.
static inline int jamzero_aoo_getsockname(int s, struct sockaddr* name, socklen_t* namelen) {
    const int result = lwip_getsockname(s, name, namelen);
    if (result == 0 && name != NULL && name->sa_family == AF_INET && *namelen >= (socklen_t)sizeof(struct sockaddr_in)) {
        struct sockaddr_in* in = (struct sockaddr_in*)name;
        struct netif* def = netif_default;
        if (in->sin_addr.s_addr == 0 && def != NULL) in->sin_addr.s_addr = ip4_addr_get_u32(netif_ip4_addr(def));
    }
    return result;
}
#ifdef __cplusplus
}
#endif
#undef getsockname
#define getsockname jamzero_aoo_getsockname
