#include "jamzero/desktop/file_browser.hpp"

#include <filesystem>
#include <initializer_list>
#include <vector>

#include "jamzero/config/paths.hpp"

#if defined(_WIN32)
#include "jamzero/windows_api.hpp"

#include <shellapi.h>
#else
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

namespace jamzero::desktop {

namespace fs = std::filesystem;

std::string packageFolderPath(const std::string& packageRoot, const std::string& packageFolder) {
    if (packageFolder.empty()) return packageRoot;
    if (!config::validatePackagePath(packageFolder, 256)) return {};
    return (fs::path(packageRoot) / packageFolder).string();
}

namespace {

bool fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}

#if !defined(_WIN32)
// Runs a program that hands its argument to another one and exits at once (`open`, `xdg-open`), and reaps it. No shell: every
// argument is one, whatever it contains
bool runHelper(const char* program, std::initializer_list<const char*> args, std::string* error) {
    std::vector<char*> argv{const_cast<char*>(program)};
    for (const char* a : args) argv.push_back(const_cast<char*>(a));
    argv.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawnp(&pid, program, nullptr, nullptr, argv.data(), environ) != 0) return fail(error, std::string("cannot start ") + program);
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? true : fail(error, std::string(program) + " failed");
}
#endif

}  // namespace

bool openInFileBrowser(const std::string& folder, std::string* error, const std::string& select) {
    if (folder.empty()) return fail(error, "no folder");
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (!fs::is_directory(folder, ec)) return fail(error, folder + ": not a folder");
    const fs::path selected = select.empty() ? fs::path() : fs::path(folder) / select;
    [[maybe_unused]] const bool reveal = !select.empty() && fs::exists(selected, ec);
#if defined(_WIN32)
    const std::wstring params = reveal ? L"/select,\"" + selected.wstring() + L"\"" : L"\"" + fs::path(folder).wstring() + L"\"";
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL));
    return result > 32 ? true : fail(error, "cannot start the file browser");
#elif defined(__APPLE__)
    // -R shows the folder that holds the entry, with the entry selected
    const std::string target = reveal ? selected.string() : folder;
    return reveal ? runHelper("open", {"-R", target.c_str()}, error) : runHelper("open", {target.c_str()}, error);
#else
    // No common way to select an entry: the folder itself
    return runHelper("xdg-open", {folder.c_str()}, error);
#endif
}

bool openUrl(const std::string& url, std::string* error) {
    // Printable ASCII after https:// only: never a file, a program or an option of the helper
    if (url.compare(0, 8, "https://") != 0 || url.size() <= 8 || url.size() > 2048) return fail(error, "not a web address");
    for (const char c : url) {
        if (c <= ' ' || c > '~') return fail(error, "not a web address");
    }
#if defined(_WIN32)
    const std::wstring wide(url.begin(), url.end());
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    return result > 32 ? true : fail(error, "cannot start the browser");
#elif defined(__APPLE__)
    return runHelper("open", {url.c_str()}, error);
#else
    return runHelper("xdg-open", {url.c_str()}, error);
#endif
}

bool showPackageInFileBrowser(const std::string& packageRoot, const std::string& highlight, std::string* error) {
    std::error_code ec;
    for (const char* sub : {"presets", "models", "impulses", "tracks"}) fs::create_directories(fs::path(packageRoot) / sub, ec);
    if (!highlight.empty() && !config::validatePackagePath(highlight, 256)) {
        if (error) *error = highlight + ": not a package folder";
        return false;
    }
    return openInFileBrowser(packageRoot, error, highlight);
}

}  // namespace jamzero::desktop
