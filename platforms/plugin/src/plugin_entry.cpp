// The exported entry of the CLAP (and of the VST3 and AU that clap-wrapper builds around the same code)
#include <clap/clap.h>

#include "plugin.hpp"

extern "C" {
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wattributes"
#endif

CLAP_EXPORT const clap_plugin_entry_t clap_entry = {
    CLAP_VERSION_INIT,
    [](const char* path) { return audionodeClapInit(path); },
    []() { audionodeClapDeinit(); },
    [](const char* id) { return audionodeClapGetFactory(id); },
};

#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif
}
