#pragma once

// Entry points of the Audio Node CLAP, kept in the static implementation library so that the CLAP, VST3 and AU bundles
// (clap-wrapper) and the tests all link the same code
bool audionodeClapInit(const char* pluginPath);
void audionodeClapDeinit();
const void* audionodeClapGetFactory(const char* factoryId);

// The plugin's package folder is desktop::defaultUserPackageDir() (created when missing) unless the AUDIONODE_PLUGIN_PACKAGE
// environment variable names another one (tests, a shared studio folder)
inline constexpr const char* kPluginPackageEnv = "AUDIONODE_PLUGIN_PACKAGE";
inline constexpr const char* kPluginId = "org.audionode.audio-node";
