#pragma once

// windows.h for our code: include this instead, so that its macros never rename ours (DeviceCapabilities would become
// DeviceCapabilitiesA in the files that saw windows.h only, and the link would fail). Nothing on the other systems.
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>  // before windows.h, which would bring the old winsock.h
#include <ws2tcpip.h>
#include <windows.h>
#undef DeviceCapabilities  // near and far stay: the other headers of the SDK need them
#endif
