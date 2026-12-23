#include "../app_scanner.h"

#if defined(__APPLE__)

#include <filesystem>
#include <fstream>
#include <vector>
#include <string>
#include <cstdlib>
#include <unistd.h>
#include <sys/wait.h>
#include <pwd.h>

namespace fs = std::filesystem;

namespace ZeroCore {

    class MacAppScanner : public IAppScanner {
    public:
        std::vector<AppInfo> EnumerateDesktopApps() override {
            std::vector<AppInfo> apps;
            std::vector<std::string> searchDirs = {
                "/Applications",
                "/System/Applications"
            };

            const char* home = getenv("HOME");
            if (!home) {
                struct passwd* pw = getpwuid(getuid());
                if (pw) home = pw->pw_dir;
            }
            if (home) {
                searchDirs.push_back(std::string(home) + "/Applications");
            }

            for (const auto& dir : searchDirs) {
                if (!fs::exists(dir)) continue;

                try {
                    for (const auto& entry : fs::directory_iterator(dir)) {
                        if (entry.is_directory() && entry.path().extension() == ".app") {
                            AppInfo info;
                            if (ParseAppBundle(entry.path(), info)) {
                                apps.push_back(info);
                            }
                        }
                    }
                } catch (...) {}
            }

            return apps;
        }

        std::vector<AppInfo> EnumerateStorePackages() override {
            std::vector<AppInfo> packages;

            // Homebrew Casks
            std::vector<std::string> brewCaskDirs = {
                "/opt/homebrew/Caskroom",
                "/usr/local/Caskroom"
            };

            for (const auto& caskDir : brewCaskDirs) {
                if (!fs::exists(caskDir)) continue;
                try {
                    for (const auto& entry : fs::directory_iterator(caskDir)) {
                        if (entry.is_directory()) {
                            std::string caskName = entry.path().filename().string();
                            AppInfo info;
                            info.id = caskName;
                            info.displayName = Utf8ToWstring(caskName);
                            info.publisher = L"Homebrew Cask";
                            info.type = AppType::SystemPackage;
                            packages.push_back(info);
                        }
                    }
                } catch (...) {}
            }

            return packages;
        }

        bool LaunchUninstall(const AppInfo& app, std::string& errorMsg) override {
            auto runArgs = [](const std::vector<std::string>& args) -> bool {
                pid_t pid = fork();
                if (pid < 0) return false;
                if (pid == 0) {
                    std::vector<char*> argv;
                    argv.reserve(args.size() + 1);
                    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
                    argv.push_back(nullptr);
                    execvp(argv[0], argv.data());
                    _exit(127);
                }
                int status = 0;
                if (waitpid(pid, &status, 0) < 0) return false;
                return WIFEXITED(status) && WEXITSTATUS(status) == 0;
            };

            std::string appPath = WstringToUtf8(app.installLocation);
            if (app.type == AppType::SystemPackage && app.publisher == L"Homebrew Cask") {
                if (app.id.empty() || app.id[0] == '-') {
                    errorMsg = "Invalid Homebrew Cask identifier.";
                    return false;
                }
                return runArgs({"brew", "uninstall", "--cask", app.id});
            }

            // Move to Trash using AppleScript with positional argv (no shell/script interpolation)
            std::error_code ec;
            if (!appPath.empty() && fs::exists(appPath, ec)) {
                bool trashed = runArgs({
                    "osascript", "-e",
                    "on run argv\ntell application \"Finder\" to delete POSIX file (item 1 of argv)\nend run",
                    appPath
                });
                if (!trashed) {
                    // Fallback to direct removal
                    try {
                        fs::remove_all(appPath);
                        return true;
                    } catch (const std::exception& e) {
                        errorMsg = e.what();
                        return false;
                    }
                }
                return true;
            }

            errorMsg = "Application path does not exist.";
            return false;
        }

        bool ForceRemove(const AppInfo& app, std::string& errorMsg) override {
            std::string appPath = WstringToUtf8(app.installLocation);
            std::error_code ec;
            if (!appPath.empty() && fs::exists(appPath, ec)) {
                try {
                    fs::remove_all(appPath);
                    return true;
                } catch (const std::exception& e) {
                    errorMsg = e.what();
                    return false;
                }
            }
            errorMsg = "Application path does not exist.";
            return false;
        }

    private:
        bool ParseAppBundle(const fs::path& appBundlePath, AppInfo& outInfo) {
            fs::path plistPath = appBundlePath / "Contents" / "Info.plist";
            std::string appName = appBundlePath.stem().string();

            outInfo.id = appName;
            outInfo.displayName = Utf8ToWstring(appName);
            std::string pStr = appBundlePath.string();
            outInfo.installLocation = Utf8ToWstring(pStr);
            outInfo.type = AppType::Desktop;

            // Simple XML property list parser for CFBundleDisplayName / CFBundleName / CFBundleShortVersionString
            if (fs::exists(plistPath)) {
                std::ifstream f(plistPath);
                std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                auto extractKey = [&](const std::string& key) -> std::string {
                    std::string tag = "<key>" + key + "</key>";
                    auto pos = content.find(tag);
                    if (pos != std::string::npos) {
                        auto valPos = content.find("<string>", pos);
                        auto endVal = content.find("</string>", valPos);
                        if (valPos != std::string::npos && endVal != std::string::npos) {
                            return content.substr(valPos + 8, endVal - (valPos + 8));
                        }
                    }
                    return "";
                };

                std::string bDisp = extractKey("CFBundleDisplayName");
                if (!bDisp.empty()) {
                    outInfo.displayName = Utf8ToWstring(bDisp);
                } else {
                    std::string bName = extractKey("CFBundleName");
                    if (!bName.empty()) {
                        outInfo.displayName = Utf8ToWstring(bName);
                    }
                }
                std::string ver = extractKey("CFBundleShortVersionString");
                if (!ver.empty()) {
                    outInfo.version = Utf8ToWstring(ver);
                }
            }

            return true;
        }
    };

    std::unique_ptr<IAppScanner> IAppScanner::CreatePlatformScanner() {
        return std::make_unique<MacAppScanner>();
    }

} // namespace ZeroCore

#endif
