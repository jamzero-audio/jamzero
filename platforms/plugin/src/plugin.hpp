#pragma once

// Entry points of the JamZero CLAP, kept in the static implementation library so that the CLAP, VST3 and AU bundles
// (clap-wrapper) and the tests all link the same code
bool jamzeroClapInit(const char* pluginPath);
void jamzeroClapDeinit();
const void* jamzeroClapGetFactory(const char* factoryId);

// The plugin's package folder is desktop::defaultUserPackageDir() (created when missing) unless the JAMZERO_PLUGIN_PACKAGE
// environment variable names another one (tests, a shared studio folder)
inline constexpr const char* kPluginPackageEnv = "JAMZERO_PLUGIN_PACKAGE";
inline constexpr const char* kPluginId = "org.jamzero.jamzero";
