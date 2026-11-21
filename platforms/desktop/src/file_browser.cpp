#include "audionode/desktop/file_browser.hpp"

#include <filesystem>

#include "audionode/config/paths.hpp"

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#else
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

namespace audionode::desktop {

namespace fs = std::filesystem;

std::string packageFolderPath(const std::string& packageRoot, const std::string& packageFolder) {
    if (packageFolder.empty()) return packageRoot;
    if (!config::validatePackagePath(packageFolder, 256)) return {};
    return (fs::path(packageRoot) / packageFolder).string();
}

bool openInFileBrowser(const std::string& folder, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (folder.empty()) return fail("no folder");
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (!fs::is_directory(folder, ec)) return fail(folder + ": not a folder");
#if defined(_WIN32)
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", fs::path(folder).wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    return result > 32 ? true : fail("cannot start the file browser");
#else
#if defined(__APPLE__)
    const char* program = "open";
#else
    const char* program = "xdg-open";
#endif
    // No shell: the folder name is one argument whatever it contains
    char* argv[] = {const_cast<char*>(program), const_cast<char*>(folder.c_str()), nullptr};
    pid_t pid = 0;
    if (posix_spawnp(&pid, program, nullptr, nullptr, argv, environ) != 0) return fail(std::string("cannot start ") + program);
    // `open` and `xdg-open` hand the folder to the browser and exit at once; reap them so no zombie is left
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? true : fail(std::string(program) + " failed");
#endif
}

}  // namespace audionode::desktop
