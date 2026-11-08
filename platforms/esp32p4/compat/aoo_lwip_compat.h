// lwIP lacks two resolver symbols that AoO's address helper references (name resolution is unused on the node)
#pragma once

#include <netdb.h>

#ifndef EAI_SYSTEM
#define EAI_SYSTEM (-11)
#endif

#ifdef __cplusplus
extern "C" {
#endif
static inline const char* gai_strerror(int) { return "name resolution failed"; }
#ifdef __cplusplus
}
#endif
