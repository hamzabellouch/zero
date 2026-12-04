#include "../app_scanner.h"

#if defined(__linux__) || !defined(_WIN32) && !defined(__APPLE__)

#include <fstream>
#include <sstream>
#include <filesystem>
#include <algorithm>
#include <cstdlib>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <pwd.h>

namespace fs = std::filesystem;

namespace ZeroCore {

    class LinuxAppScanner : public IAppScanner {
    public:
        std::vector<AppInfo> EnumerateDesktopApps() override {
            std::vector<AppInfo> apps;
            std::vector<std::string> searchDirs = {
                "/usr/share/applications",
                "/usr/local/share/applications",
                "/var/lib/flatpak/exports/share/applications",
                "/var/lib/snapd/desktop/applications"
            };

            const char* home = getenv("HOME");
            if (!home) {
                struct passwd* pw = getpwuid(getuid());
                if (pw) home = pw->pw_dir;
            }
            if (home) {
                searchDirs.push_back(std::string(home) + "/.local/share/applications");
            }

            for (const auto& dir : searchDirs) {
                std::error_code ec;
                if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) continue;

                for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
                     !ec && it != end; it.increment(ec)) {
                    const auto& entry = *it;
                    if (entry.path().extension() == ".desktop") {
                        AppInfo info;
                        if (ParseDesktopFile(entry.path().string(), info)) {
                            apps.push_back(info);
                        }
                    }
                }
            }

            // Deduplicate by displayName
            std::vector<AppInfo> uniqueApps;
            for (const auto& a : apps) {
                bool exists = false;
                for (const auto& u : uniqueApps) {
                    if (u.displayName == a.displayName) {
                        exists = true;
                        break;
                    }
                }
                if (!exists) uniqueApps.push_back(a);
            }

            return uniqueApps;
        }

        std::vector<AppInfo> EnumerateStorePackages() override {
            std::vector<AppInfo> packages;

            // 1. Flatpak apps
            if (fs::exists("/usr/bin/flatpak")) {
                FILE* fp = popen("flatpak list --app --columns=application,name,version 2>/dev/null", "r");
                if (fp) {
                    char line[512];
                    while (fgets(line, sizeof(line), fp)) {
                        std::string s(line);
                        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
                        std::stringstream ss(s);
                        std::string id, name, ver;
                        if (std::getline(ss, id, '\t') && std::getline(ss, name, '\t')) {
                            std::getline(ss, ver, '\t');
                            if (!id.empty() && !name.empty()) {
                                AppInfo info;
                                info.id = id;
                                info.displayName = Utf8ToWstring(name);
                                info.version = Utf8ToWstring(ver);
                                info.publisher = L"Flatpak";
                                info.type = AppType::Sandboxed;
                                packages.push_back(info);
                            }
                        }
                    }
                    pclose(fp);
                }
            }

            // 2. Snap apps
            if (fs::exists("/usr/bin/snap")) {
                FILE* fp = popen("snap list 2>/dev/null", "r");
                if (fp) {
                    char line[512];
                    bool first = true;
                    while (fgets(line, sizeof(line), fp)) {
                        if (first) { first = false; continue; }
                        std::string s(line);
                        std::stringstream ss(s);
                        std::string name, ver;
                        if (ss >> name >> ver) {
                            if (name == "core" || name == "snapd" || name == "bare") continue;
                            AppInfo info;
                            info.id = name;
                            info.displayName = Utf8ToWstring(name);
                            info.version = Utf8ToWstring(ver);
                            info.publisher = L"Snap";
                            info.type = AppType::Sandboxed;
                            packages.push_back(info);
                        }
                    }
                    pclose(fp);
                }
            }

            return packages;
        }

        bool LaunchUninstall(const AppInfo& app, std::string& errorMsg) override {
            if (app.id.empty() || app.id[0] == '-') {
                errorMsg = "Invalid package identifier.";
                return false;
            }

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

            if (app.type == AppType::Sandboxed) {
                if (app.publisher == L"Flatpak") {
                    return runArgs({"flatpak", "uninstall", "-y", app.id});
                }
                if (app.publisher == L"Snap") {
                    return runArgs({"pkexec", "snap", "remove", app.id});
                }
            }

            // Fallback for native package manager
            std::error_code ec;
            if (fs::exists("/usr/bin/apt-get", ec)) {
                return runArgs({"pkexec", "apt-get", "remove", "-y", app.id});
            }
            if (fs::exists("/usr/bin/dnf", ec)) {
                return runArgs({"pkexec", "dnf", "remove", "-y", app.id});
            }
            if (fs::exists("/usr/bin/pacman", ec)) {
                return runArgs({"pkexec", "pacman", "-R", "--noconfirm", app.id});
            }

            errorMsg = "No suitable uninstaller found for package.";
            return false;
        }

        bool ForceRemove(const AppInfo& app, std::string& errorMsg) override {
            return LaunchUninstall(app, errorMsg);
        }

    private:
        bool ParseDesktopFile(const std::string& path, AppInfo& outInfo) {
            std::ifstream file(path);
            if (!file.is_open()) return false;

            std::string line;
            bool isDesktopEntry = false;
            std::string name, exec, icon, version, noDisplay;

            while (std::getline(file, line)) {
                // Trim leading/trailing whitespace
                if (line.empty() || line[0] == '#') continue;
                if (line[0] == '[') {
                    isDesktopEntry = (line == "[Desktop Entry]");
                    continue;
                }
                if (!isDesktopEntry) continue;

                auto eqPos = line.find('=');
                if (eqPos == std::string::npos) continue;

                std::string key = line.substr(0, eqPos);
                std::string val = line.substr(eqPos + 1);

                if (key == "Name" && name.empty()) name = val;
                else if (key == "Exec" && exec.empty()) exec = val;
                else if (key == "Icon" && icon.empty()) icon = val;
                else if (key == "Version" && version.empty()) version = val;
                else if (key == "NoDisplay") noDisplay = val;
            }

            if (noDisplay == "true" || name.empty()) return false;

            outInfo.id = fs::path(path).stem().string();
            outInfo.displayName = Utf8ToWstring(name);
            outInfo.version = Utf8ToWstring(version);
            outInfo.iconPath = Utf8ToWstring(icon);
            outInfo.installLocation = Utf8ToWstring(path);
            outInfo.type = AppType::Desktop;
            return true;
        }
    };

    std::unique_ptr<IAppScanner> IAppScanner::CreatePlatformScanner() {
        return std::make_unique<LinuxAppScanner>();
    }

} // namespace ZeroCore

#endif
