#pragma once

#include <string>

namespace audionode::desktop {

// Shows a folder in the computer's file browser (Finder, Explorer, the desktop's file manager), creating it when missing.
// The browser runs as its own process; nothing waits for it. False with a reason when it cannot be started.
bool openInFileBrowser(const std::string& folder, std::string* error = nullptr);

// Absolute path of the package folder `packageFolder` ("presets/Blues") below `packageRoot`; empty when the name is not a
// plain package path
std::string packageFolderPath(const std::string& packageRoot, const std::string& packageFolder);

}  // namespace audionode::desktop
