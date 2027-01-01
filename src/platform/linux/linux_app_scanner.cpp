#include "../app_scanner.h"

#if defined(__linux__) || !defined(_WIN32) && !defined(__APPLE__)

#include <fstream>
#include <sstream>
#include <filesystem>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <cstdlib>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <ctime>
#include <thread>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <pwd.h>

namespace fs = std::filesystem;

namespace ZeroCore {

    namespace {
        std::string Trim(const std::string& s) {
            size_t start = 0;
            while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
            size_t end = s.size();
            while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
            return s.substr(start, end - start);
        }

        std::string ToLowerAscii(std::string s) {
            std::transform(s.begin(), s.end(), s.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }

        std::string GetHomeDir() {
            const char* home = std::getenv("HOME");
            if (home && home[0] != '\0') return home;
            struct passwd* pw = getpwuid(getuid());
            return (pw && pw->pw_dir) ? std::string(pw->pw_dir) : std::string();
        }

        std::string FormatSizeBytes(uint64_t bytes) {
            if (bytes == 0) return "";
            const double KB = 1024.0;
            const double MB = KB * 1024.0;
            const double GB = MB * 1024.0;
            char buf[64];
            if (bytes >= GB) std::snprintf(buf, sizeof(buf), "%.1f GB", bytes / GB);
            else if (bytes >= MB) std::snprintf(buf, sizeof(buf), "%.1f MB", bytes / MB);
            else std::snprintf(buf, sizeof(buf), "%.1f KB", bytes / KB);
            return buf;
        }

        uint64_t ParseFlatpakSize(const std::string& raw) {
            // Normalizes strings like "123.4 MB", "123,4\xC2\xA0MB", "1.2 GB", "450 kB"
            std::string cleaned;
            cleaned.reserve(raw.size());
            for (size_t i = 0; i < raw.size(); ++i) {
                unsigned char c = static_cast<unsigned char>(raw[i]);
                if (c == 0xC2 && i + 1 < raw.size() && static_cast<unsigned char>(raw[i + 1]) == 0xA0) {
                    cleaned.push_back(' ');
                    ++i;
                } else if (c == ',') {
                    cleaned.push_back('.');
                } else {
                    cleaned.push_back(static_cast<char>(c));
                }
            }
            std::stringstream ss(Trim(cleaned));
            double val = 0.0;
            std::string unit;
            if (!(ss >> val) || val <= 0.0) return 0;
            ss >> unit;
            unit = ToLowerAscii(unit);
            if (unit.rfind("gb", 0) == 0 || unit.rfind("gib", 0) == 0) return static_cast<uint64_t>(val * 1024.0 * 1024.0 * 1024.0);
            if (unit.rfind("mb", 0) == 0 || unit.rfind("mib", 0) == 0) return static_cast<uint64_t>(val * 1024.0 * 1024.0);
            if (unit.rfind("kb", 0) == 0 || unit.rfind("kib", 0) == 0) return static_cast<uint64_t>(val * 1024.0);
            if (unit.rfind("tb", 0) == 0 || unit.rfind("tib", 0) == 0) return static_cast<uint64_t>(val * 1024.0 * 1024.0 * 1024.0 * 1024.0);
            if (unit == "b" || unit.rfind("byte", 0) == 0) return static_cast<uint64_t>(val);
            return 0;
        }

        bool RunArgs(const std::vector<std::string>& args) {
            if (args.empty()) return false;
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
            pid_t ret;
            do {
                ret = waitpid(pid, &status, 0);
            } while (ret < 0 && errno == EINTR);
            if (ret < 0) return false;
            return WIFEXITED(status) && WEXITSTATUS(status) == 0;
        }

        std::string RunCapture(const std::vector<std::string>& args, bool* succeeded = nullptr) {
            if (succeeded) *succeeded = false;
            if (args.empty()) return "";
            int pipeFd[2];
            if (pipe(pipeFd) != 0) return "";

            pid_t pid = fork();
            if (pid < 0) {
                close(pipeFd[0]);
                close(pipeFd[1]);
                return "";
            }
            if (pid == 0) {
                close(pipeFd[0]);
                dup2(pipeFd[1], STDOUT_FILENO);
                close(pipeFd[1]);
                int devNull = open("/dev/null", O_WRONLY);
                if (devNull >= 0) {
                    dup2(devNull, STDERR_FILENO);
                    close(devNull);
                }
                std::vector<char*> argv;
                argv.reserve(args.size() + 1);
                for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
                argv.push_back(nullptr);
                execvp(argv[0], argv.data());
                _exit(127);
            }

            close(pipeFd[1]);
            std::string output;
            char buf[4096];
            ssize_t n = 0;
            while ((n = read(pipeFd[0], buf, sizeof(buf))) > 0) {
                output.append(buf, static_cast<size_t>(n));
            }
            close(pipeFd[0]);

            int status = 0;
            if (waitpid(pid, &status, 0) >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                if (succeeded) *succeeded = true;
            }
            return output;
        }

        std::string ResolveExecutableInPath(const std::string& bin) {
            if (bin.empty()) return "";
            if (bin.find('/') != std::string::npos) {
                std::error_code ec;
                if (fs::exists(bin, ec)) {
                    fs::path canon = fs::weakly_canonical(bin, ec);
                    return ec ? bin : canon.string();
                }
                return bin;
            }
            const char* pathEnv = std::getenv("PATH");
            if (!pathEnv) return "";
            std::stringstream ss(pathEnv);
            std::string dir;
            while (std::getline(ss, dir, ':')) {
                if (dir.empty()) continue;
                fs::path candidate = fs::path(dir) / bin;
                if (access(candidate.c_str(), X_OK) == 0) {
                    std::error_code ec;
                    fs::path canon = fs::weakly_canonical(candidate, ec);
                    return ec ? candidate.string() : canon.string();
                }
            }
            return "";
        }

        std::vector<std::string> TokenizeExec(const std::string& execLine) {
            std::vector<std::string> tokens;
            std::string cur;
            bool inSingle = false;
            bool inDouble = false;
            bool escaped = false;

            for (char c : execLine) {
                if (escaped) {
                    cur.push_back(c);
                    escaped = false;
                    continue;
                }
                if (c == '\\' && !inSingle) {
                    escaped = true;
                    continue;
                }
                if (c == '\'' && !inDouble) {
                    inSingle = !inSingle;
                    continue;
                }
                if (c == '"' && !inSingle) {
                    inDouble = !inDouble;
                    continue;
                }
                if (std::isspace(static_cast<unsigned char>(c)) && !inSingle && !inDouble) {
                    if (!cur.empty()) {
                        tokens.push_back(cur);
                        cur.clear();
                    }
                    continue;
                }
                cur.push_back(c);
            }
            if (!cur.empty()) tokens.push_back(cur);
            return tokens;
        }

        void FillFileDate(const std::string& path, AppInfo& info) {
            struct stat st{};
            if (stat(path.c_str(), &st) != 0) return;
            struct tm tmBuf{};
            if (!localtime_r(&st.st_mtime, &tmBuf)) return;
            char dateBuf[32];
            std::snprintf(dateBuf, sizeof(dateBuf), "%04d-%02d-%02d",
                          tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday);
            info.installDate = Utf8ToWstring(dateBuf);
            info.installDateSortKey = static_cast<uint64_t>(tmBuf.tm_year + 1900) * 10000ULL +
                                      static_cast<uint64_t>(tmBuf.tm_mon + 1) * 100ULL +
                                      static_cast<uint64_t>(tmBuf.tm_mday);
        }

        struct PkgMeta {
            std::string name;
            std::string version;
            std::string publisher;
            uint64_t sizeBytes = 0;
        };

        struct DesktopEntry {
            std::string desktopPath;
            std::string stem;
            std::string name;
            std::string execLine;
            std::string resolvedExe;
            std::string icon;
            std::string flatpakId;
            std::string snapName;
            bool isFlatpak = false;
            bool isSnap = false;
        };

        bool IsSafePackageId(const std::string& id) {
            if (id.empty() || id[0] == '-') return false;
            for (unsigned char c : id) {
                if (std::isspace(c) || c < 0x20) return false;
            }
            return true;
        }

        std::string StripDesktopPrefix(const std::string& id) {
            const std::string prefix = "desktop:";
            if (id.rfind(prefix, 0) == 0) return id.substr(prefix.size());
            return id;
        }
    }

    class LinuxAppScanner : public IAppScanner {
    public:
        std::vector<AppInfo> EnumerateDesktopApps() override {
            const std::string home = GetHomeDir();
            std::vector<std::string> searchDirs = {
                "/usr/share/applications",
                "/usr/local/share/applications",
                "/var/lib/flatpak/exports/share/applications",
                "/var/lib/snapd/desktop/applications"
            };
            if (!home.empty()) {
                searchDirs.push_back(home + "/.local/share/flatpak/exports/share/applications");
                searchDirs.push_back(home + "/.local/share/applications");
            }

            std::vector<DesktopEntry> entries;
            std::unordered_set<std::string> seenNames;

            for (const auto& dir : searchDirs) {
                std::error_code ec;
                if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) continue;

                for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
                     !ec && it != end; it.increment(ec)) {
                    const auto& entry = *it;
                    if (entry.path().extension() != ".desktop") continue;

                    DesktopEntry de;
                    if (!ParseDesktopFile(entry.path().string(), de)) continue;

                    std::string lowerName = ToLowerAscii(de.name);
                    if (seenNames.count(lowerName)) continue;
                    seenNames.insert(lowerName);
                    entries.push_back(std::move(de));
                }
            }

            // One-shot package metadata lookups
            auto flatpakMap = LoadFlatpakMap();
            auto snapMap = LoadSnapMap();
            auto dpkgPkgs = LoadDpkgPackages();
            std::unordered_map<std::string, std::string> pathToDpkg;
            if (!dpkgPkgs.empty()) {
                std::vector<std::string> pathsToQuery;
                for (const auto& de : entries) {
                    if (!de.isFlatpak && !de.isSnap && !de.resolvedExe.empty()) {
                        pathsToQuery.push_back(de.resolvedExe);
                    }
                }
                pathToDpkg = ResolvePathsWithDpkg(pathsToQuery);
            }
            std::unordered_map<std::string, PkgMeta> rpmPkgs;
            std::unordered_map<std::string, PkgMeta> pacmanPkgs;
            if (dpkgPkgs.empty()) {
                rpmPkgs = LoadRpmPackages();
                if (rpmPkgs.empty()) {
                    pacmanPkgs = LoadPacmanPackages();
                }
            }

            std::vector<AppInfo> apps;
            apps.reserve(entries.size());

            for (const auto& de : entries) {
                AppInfo info;
                info.displayName = Utf8ToWstring(de.name);
                info.iconPath = Utf8ToWstring(de.icon);
                info.uninstallString = Utf8ToWstring(de.desktopPath);

                if (de.isFlatpak && !de.flatpakId.empty()) {
                    info.id = de.flatpakId;
                    info.type = AppType::Sandboxed;
                    info.publisher = L"Flatpak";
                    auto itFp = flatpakMap.find(de.flatpakId);
                    if (itFp != flatpakMap.end()) {
                        info.version = Utf8ToWstring(itFp->second.version);
                        info.estimatedSizeBytes = itFp->second.sizeBytes;
                        info.sizeFormatted = Utf8ToWstring(FormatSizeBytes(itFp->second.sizeBytes));
                    }
                    std::error_code ec;
                    std::string sysFpDir = "/var/lib/flatpak/app/" + de.flatpakId + "/current/active";
                    std::string userFpDir = home.empty() ? "" : (home + "/.local/share/flatpak/app/" + de.flatpakId + "/current/active");
                    if (fs::exists(sysFpDir, ec)) info.installLocation = Utf8ToWstring(sysFpDir);
                    else if (!userFpDir.empty() && fs::exists(userFpDir, ec)) info.installLocation = Utf8ToWstring(userFpDir);
                    else info.installLocation = Utf8ToWstring(de.desktopPath);
                } else if (de.isSnap && !de.snapName.empty()) {
                    info.id = de.snapName;
                    info.type = AppType::Sandboxed;
                    info.publisher = L"Snap";
                    auto itSn = snapMap.find(de.snapName);
                    if (itSn != snapMap.end()) {
                        info.version = Utf8ToWstring(itSn->second.version);
                    }
                    std::error_code ec;
                    std::string snapDir = "/snap/" + de.snapName + "/current";
                    if (fs::exists(snapDir, ec)) info.installLocation = Utf8ToWstring(snapDir);
                    else info.installLocation = Utf8ToWstring(de.desktopPath);
                } else {
                    info.type = AppType::Desktop;
                    bool matchedPkg = false;

                    // 1. dpkg exact owner lookup
                    if (!de.resolvedExe.empty()) {
                        auto itOwner = pathToDpkg.find(de.resolvedExe);
                        if (itOwner != pathToDpkg.end()) {
                            auto itMeta = dpkgPkgs.find(itOwner->second);
                            if (itMeta != dpkgPkgs.end()) {
                                info.id = itMeta->second.name;
                                info.version = Utf8ToWstring(itMeta->second.version);
                                info.publisher = Utf8ToWstring(itMeta->second.publisher);
                                info.estimatedSizeBytes = itMeta->second.sizeBytes;
                                info.sizeFormatted = Utf8ToWstring(FormatSizeBytes(itMeta->second.sizeBytes));
                                matchedPkg = true;
                            }
                        }
                    }

                    // 2. RPM / Pacman name lookup fallback
                    if (!matchedPkg && (!rpmPkgs.empty() || !pacmanPkgs.empty())) {
                        const auto& pkgMap = !rpmPkgs.empty() ? rpmPkgs : pacmanPkgs;
                        std::string exeBase = de.resolvedExe.empty() ? "" : fs::path(de.resolvedExe).filename().string();
                        for (const std::string& candidate : { exeBase, de.stem, ToLowerAscii(de.stem) }) {
                            if (candidate.empty()) continue;
                            auto itMeta = pkgMap.find(candidate);
                            if (itMeta != pkgMap.end()) {
                                info.id = itMeta->second.name;
                                info.version = Utf8ToWstring(itMeta->second.version);
                                info.publisher = Utf8ToWstring(itMeta->second.publisher);
                                info.estimatedSizeBytes = itMeta->second.sizeBytes;
                                info.sizeFormatted = Utf8ToWstring(FormatSizeBytes(itMeta->second.sizeBytes));
                                matchedPkg = true;
                                break;
                            }
                        }
                    }

                    if (!matchedPkg) {
                        info.id = "desktop:" + de.stem;
                    }

                    // Friendly install location for "Installation Folder"
                    if (!de.resolvedExe.empty()) {
                        if (de.resolvedExe.rfind("/opt/", 0) == 0) {
                            auto slash = de.resolvedExe.find('/', 5);
                            if (slash != std::string::npos) info.installLocation = Utf8ToWstring(de.resolvedExe.substr(0, slash));
                            else info.installLocation = Utf8ToWstring(fs::path(de.resolvedExe).parent_path().string());
                        } else {
                            info.installLocation = Utf8ToWstring(fs::path(de.resolvedExe).parent_path().string());
                        }
                    } else {
                        info.installLocation = Utf8ToWstring(de.desktopPath);
                    }
                }

                FillFileDate(de.desktopPath, info);
                apps.push_back(std::move(info));
            }

            return apps;
        }

        std::vector<AppInfo> EnumerateStorePackages() override {
            std::vector<AppInfo> packages;

            for (const auto& kv : LoadFlatpakMap()) {
                AppInfo info;
                info.id = kv.first;
                info.displayName = Utf8ToWstring(kv.second.name.empty() ? kv.first : kv.second.name);
                info.version = Utf8ToWstring(kv.second.version);
                info.publisher = L"Flatpak";
                info.estimatedSizeBytes = kv.second.sizeBytes;
                info.sizeFormatted = Utf8ToWstring(FormatSizeBytes(kv.second.sizeBytes));
                info.type = AppType::Sandboxed;
                packages.push_back(std::move(info));
            }

            for (const auto& kv : LoadSnapMap()) {
                AppInfo info;
                info.id = kv.first;
                info.displayName = Utf8ToWstring(kv.first);
                info.version = Utf8ToWstring(kv.second.version);
                info.publisher = L"Snap";
                info.type = AppType::Sandboxed;
                packages.push_back(std::move(info));
            }

            return packages;
        }

        bool IsGenericProcessName(const std::string& lower) {
            static const std::unordered_set<std::string> kGeneric = {
                "sh", "bash", "zsh", "dash", "fish", "python", "python3",
                "perl", "ruby", "node", "nodejs", "java", "env", "zero",
                "systemd", "init", "gnome-shell", "plasmashell", "xorg", "wayland"
            };
            return kGeneric.count(lower) > 0;
        }

        void TerminateMatchingAppProcesses(const AppInfo& app) {
            const std::string lowerId = ToLowerAscii(app.id);
            const bool isSnap = (app.type == AppType::Sandboxed && app.publisher == L"Snap");
            const std::string snapPrefix = "/snap/" + app.id + "/";
            const pid_t selfPid = getpid();

            std::error_code ec;
            if (!fs::exists("/proc", ec)) return;

            std::vector<pid_t> targets;
            for (fs::directory_iterator it("/proc", fs::directory_options::skip_permission_denied, ec), end;
                 !ec && it != end; it.increment(ec)) {
                const std::string dirName = it->path().filename().string();
                if (dirName.empty() || !std::all_of(dirName.begin(), dirName.end(), [](unsigned char c) { return std::isdigit(c); })) {
                    continue;
                }
                pid_t pid = static_cast<pid_t>(std::strtol(dirName.c_str(), nullptr, 10));
                if (pid <= 1 || pid == selfPid) continue;

                std::error_code linkEc;
                fs::path exePath = fs::read_symlink(it->path() / "exe", linkEc);
                if (linkEc) continue;

                const std::string exeStr = exePath.string();
                const std::string exeBase = ToLowerAscii(exePath.filename().string());
                bool match = false;

                if (isSnap && !app.id.empty()) {
                    if (exeStr.rfind(snapPrefix, 0) == 0) match = true;
                } else if (!lowerId.empty() && lowerId.size() >= 4 && !IsGenericProcessName(lowerId)) {
                    if (exeBase == lowerId) match = true;
                }
                if (match) targets.push_back(pid);
            }

            if (targets.empty()) return;
            for (pid_t p : targets) kill(p, SIGTERM);
            for (int step = 0; step < 10; ++step) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                bool anyAlive = false;
                for (pid_t p : targets) {
                    if (kill(p, 0) == 0) { anyAlive = true; break; }
                }
                if (!anyAlive) return;
            }
            for (pid_t p : targets) {
                if (kill(p, 0) == 0) kill(p, SIGKILL);
            }
        }

        enum class LinuxPkgBackend { None, Apt, Dnf, Pacman };

        LinuxPkgBackend DetectPackageBackend(const std::string& pkgId) {
            std::error_code ec;
            if (fs::exists("/usr/bin/dpkg-query", ec) && RunArgs({"dpkg-query", "-W", pkgId})) {
                if (fs::exists("/usr/bin/apt-get", ec)) return LinuxPkgBackend::Apt;
            }
            if (fs::exists("/usr/bin/rpm", ec) && RunArgs({"rpm", "-q", pkgId})) {
                if (fs::exists("/usr/bin/dnf", ec)) return LinuxPkgBackend::Dnf;
            }
            if (fs::exists("/usr/bin/pacman", ec) && RunArgs({"pacman", "-Q", pkgId})) {
                return LinuxPkgBackend::Pacman;
            }
            if (fs::exists("/usr/bin/apt-get", ec)) return LinuxPkgBackend::Apt;
            if (fs::exists("/usr/bin/dnf", ec)) return LinuxPkgBackend::Dnf;
            if (fs::exists("/usr/bin/pacman", ec)) return LinuxPkgBackend::Pacman;
            return LinuxPkgBackend::None;
        }

        bool UninstallInternal(const AppInfo& app, bool forceMode, std::string& errorMsg) {
            if (app.id.empty() || app.id.rfind("desktop:", 0) == 0) {
                errorMsg = "Could not determine the system package for this desktop entry.";
                return false;
            }
            if (!IsSafePackageId(app.id)) {
                errorMsg = "Invalid package identifier.";
                return false;
            }

            if (app.type == AppType::Sandboxed) {
                if (app.publisher == L"Flatpak") {
                    if (forceMode) {
                        RunArgs({"flatpak", "kill", app.id});
                        if (RunArgs({"flatpak", "uninstall", "-y", "--delete-data", app.id})) return true;
                    }
                    if (RunArgs({"flatpak", "uninstall", "-y", app.id})) return true;
                    errorMsg = "Failed to uninstall Flatpak package '" + app.id + "'.";
                    return false;
                }
                if (app.publisher == L"Snap") {
                    if (forceMode) {
                        TerminateMatchingAppProcesses(app);
                        if (RunArgs({"pkexec", "snap", "remove", "--purge", app.id})) return true;
                    } else {
                        if (RunArgs({"pkexec", "snap", "remove", app.id})) return true;
                    }
                    errorMsg = "Failed to remove Snap package '" + app.id + "'.";
                    return false;
                }
            }

            if (forceMode) {
                TerminateMatchingAppProcesses(app);
            }

            switch (DetectPackageBackend(app.id)) {
                case LinuxPkgBackend::Apt:
                    if (RunArgs({"pkexec", "apt-get", forceMode ? "purge" : "remove", "-y", app.id})) return true;
                    errorMsg = "apt-get failed to remove package '" + app.id + "'.";
                    return false;
                case LinuxPkgBackend::Dnf:
                    if (RunArgs({"pkexec", "dnf", "remove", "-y", app.id})) return true;
                    errorMsg = "dnf failed to remove package '" + app.id + "'.";
                    return false;
                case LinuxPkgBackend::Pacman:
                    if (RunArgs({"pkexec", "pacman", "-R", "--noconfirm", app.id})) return true;
                    errorMsg = "pacman failed to remove package '" + app.id + "'.";
                    return false;
                case LinuxPkgBackend::None:
                    break;
            }

            errorMsg = "No supported package manager (apt/dnf/pacman) was found.";
            return false;
        }

        bool LaunchUninstall(const AppInfo& app, std::string& errorMsg) override {
            return UninstallInternal(app, false, errorMsg);
        }

        bool ForceRemove(const AppInfo& app, std::string& errorMsg) override {
            if (app.id.rfind("desktop:", 0) == 0) {
                const std::string home = GetHomeDir();
                const std::string desktopFile = WstringToUtf8(app.uninstallString);
                if (!home.empty() && !desktopFile.empty() &&
                    desktopFile.rfind(home + "/.local/share/applications/", 0) == 0) {
                    std::error_code ec;
                    if (fs::remove(desktopFile, ec)) return true;
                    errorMsg = "Failed to remove user desktop entry: " + desktopFile;
                    return false;
                }
                errorMsg = "Unmapped system desktop entry (" + StripDesktopPrefix(app.id) + ") cannot be force-removed automatically.";
                return false;
            }
            return UninstallInternal(app, true, errorMsg);
        }

    private:
        std::unordered_map<std::string, PkgMeta> LoadFlatpakMap() {
            std::unordered_map<std::string, PkgMeta> map;
            std::error_code ec;
            if (!fs::exists("/usr/bin/flatpak", ec)) return map;
            bool ok = false;
            std::string out = RunCapture({"flatpak", "list", "--app", "--columns=application,name,version,size"}, &ok);
            if (!ok || out.empty()) return map;
            std::istringstream iss(out);
            std::string line;
            while (std::getline(iss, line)) {
                line = Trim(line);
                if (line.empty()) continue;
                std::stringstream ss(line);
                std::string id, name, ver, sizeStr;
                if (std::getline(ss, id, '\t') && std::getline(ss, name, '\t')) {
                    std::getline(ss, ver, '\t');
                    std::getline(ss, sizeStr, '\t');
                    id = Trim(id);
                    if (id.empty()) continue;
                    PkgMeta meta;
                    meta.name = Trim(name);
                    meta.version = Trim(ver);
                    meta.sizeBytes = ParseFlatpakSize(sizeStr);
                    meta.publisher = "Flatpak";
                    map[id] = std::move(meta);
                }
            }
            return map;
        }

        std::unordered_map<std::string, PkgMeta> LoadSnapMap() {
            std::unordered_map<std::string, PkgMeta> map;
            std::error_code ec;
            if (!fs::exists("/usr/bin/snap", ec)) return map;
            bool ok = false;
            std::string out = RunCapture({"snap", "list"}, &ok);
            if (!ok || out.empty()) return map;
            std::istringstream iss(out);
            std::string line;
            bool first = true;
            while (std::getline(iss, line)) {
                if (first) { first = false; continue; }
                std::stringstream ss(line);
                std::string name, ver;
                if (ss >> name >> ver) {
                    if (name == "core" || name == "snapd" || name == "bare") continue;
                    PkgMeta meta;
                    meta.name = name;
                    meta.version = ver;
                    meta.publisher = "Snap";
                    map[name] = std::move(meta);
                }
            }
            return map;
        }

        std::unordered_map<std::string, PkgMeta> LoadDpkgPackages() {
            std::unordered_map<std::string, PkgMeta> map;
            std::error_code ec;
            if (!fs::exists("/usr/bin/dpkg-query", ec)) return map;
            bool ok = false;
            std::string out = RunCapture({
                "dpkg-query", "-W",
                "-f=${Package}\t${Version}\t${Installed-Size}\t${Maintainer}\n"
            }, &ok);
            if (!ok || out.empty()) return map;
            std::istringstream iss(out);
            std::string line;
            while (std::getline(iss, line)) {
                std::stringstream ss(line);
                std::string pkg, ver, kbStr, maint;
                if (std::getline(ss, pkg, '\t')) {
                    std::getline(ss, ver, '\t');
                    std::getline(ss, kbStr, '\t');
                    std::getline(ss, maint, '\t');
                    pkg = Trim(pkg);
                    if (pkg.empty()) continue;
                    PkgMeta meta;
                    meta.name = pkg;
                    meta.version = Trim(ver);
                    meta.publisher = Trim(maint);
                    try {
                        uint64_t kb = kbStr.empty() ? 0 : std::stoull(Trim(kbStr));
                        meta.sizeBytes = kb * 1024ULL;
                    } catch (...) {}
                    map[pkg] = std::move(meta);
                }
            }
            return map;
        }

        std::unordered_map<std::string, std::string> ResolvePathsWithDpkg(const std::vector<std::string>& paths) {
            std::unordered_map<std::string, std::string> result;
            std::error_code ec;
            if (!fs::exists("/usr/bin/dpkg", ec) || paths.empty()) return result;

            std::unordered_set<std::string> uniquePaths;
            std::vector<std::string> queryList;
            for (const auto& p : paths) {
                if (p.empty() || p[0] != '/') continue;
                if (uniquePaths.insert(p).second) queryList.push_back(p);
                // On usrmerge distros dpkg DB may record /bin/foo while weakly_canonical returns /usr/bin/foo
                if (p.rfind("/usr/bin/", 0) == 0) {
                    std::string alt = p.substr(4);
                    if (uniquePaths.insert(alt).second) queryList.push_back(alt);
                }
            }

            const size_t kBatchSize = 150;
            for (size_t offset = 0; offset < queryList.size(); offset += kBatchSize) {
                std::vector<std::string> args = { "dpkg", "-S", "--" };
                size_t end = std::min(offset + kBatchSize, queryList.size());
                for (size_t i = offset; i < end; ++i) args.push_back(queryList[i]);

                std::string out = RunCapture(args);
                std::istringstream iss(out);
                std::string line;
                while (std::getline(iss, line)) {
                    auto colon = line.find(": ");
                    if (colon == std::string::npos) continue;
                    std::string pkgPart = Trim(line.substr(0, colon));
                    std::string filePart = Trim(line.substr(colon + 2));
                    auto comma = pkgPart.find(',');
                    if (comma != std::string::npos) pkgPart = Trim(pkgPart.substr(0, comma));
                    auto archColon = pkgPart.find(':');
                    if (archColon != std::string::npos) pkgPart = Trim(pkgPart.substr(0, archColon));
                    if (!pkgPart.empty() && !filePart.empty()) {
                        result[filePart] = pkgPart;
                        if (filePart.rfind("/bin/", 0) == 0) {
                            result["/usr" + filePart] = pkgPart;
                        }
                    }
                }
            }
            return result;
        }

        std::unordered_map<std::string, PkgMeta> LoadRpmPackages() {
            std::unordered_map<std::string, PkgMeta> map;
            std::error_code ec;
            if (!fs::exists("/usr/bin/rpm", ec)) return map;
            bool ok = false;
            std::string out = RunCapture({
                "rpm", "-qa", "--qf", "%{NAME}\t%{VERSION}-%{RELEASE}\t%{SIZE}\t%{VENDOR}\n"
            }, &ok);
            if (!ok || out.empty()) return map;
            std::istringstream iss(out);
            std::string line;
            while (std::getline(iss, line)) {
                std::stringstream ss(line);
                std::string pkg, ver, szStr, vendor;
                if (std::getline(ss, pkg, '\t')) {
                    std::getline(ss, ver, '\t');
                    std::getline(ss, szStr, '\t');
                    std::getline(ss, vendor, '\t');
                    pkg = Trim(pkg);
                    if (pkg.empty()) continue;
                    PkgMeta meta;
                    meta.name = pkg;
                    meta.version = Trim(ver);
                    meta.publisher = Trim(vendor);
                    try {
                        meta.sizeBytes = szStr.empty() ? 0 : std::stoull(Trim(szStr));
                    } catch (...) {}
                    map[pkg] = std::move(meta);
                }
            }
            return map;
        }

        std::unordered_map<std::string, PkgMeta> LoadPacmanPackages() {
            std::unordered_map<std::string, PkgMeta> map;
            std::error_code ec;
            if (!fs::exists("/usr/bin/pacman", ec)) return map;
            bool ok = false;
            std::string out = RunCapture({"pacman", "-Q"}, &ok);
            if (!ok || out.empty()) return map;
            std::istringstream iss(out);
            std::string line;
            while (std::getline(iss, line)) {
                std::stringstream ss(line);
                std::string pkg, ver;
                if (ss >> pkg >> ver) {
                    PkgMeta meta;
                    meta.name = pkg;
                    meta.version = ver;
                    map[pkg] = std::move(meta);
                }
            }
            return map;
        }

        bool ParseDesktopFile(const std::string& path, DesktopEntry& out) {
            std::ifstream file(path);
            if (!file.is_open()) return false;

            std::string line;
            bool isDesktopEntry = false;
            std::string typeVal, name, execVal, icon, noDisplay, hidden, xFlatpak, xSnapInstance;

            while (std::getline(file, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                std::string trimmed = Trim(line);
                if (trimmed.empty() || trimmed[0] == '#') continue;
                if (trimmed[0] == '[') {
                    isDesktopEntry = (trimmed == "[Desktop Entry]");
                    continue;
                }
                if (!isDesktopEntry) continue;

                auto eqPos = trimmed.find('=');
                if (eqPos == std::string::npos) continue;

                std::string key = Trim(trimmed.substr(0, eqPos));
                std::string val = Trim(trimmed.substr(eqPos + 1));

                if (key == "Type" && typeVal.empty()) typeVal = val;
                else if (key == "Name" && name.empty()) name = val;
                else if (key == "Exec" && execVal.empty()) execVal = val;
                else if (key == "Icon" && icon.empty()) icon = val;
                else if (key == "NoDisplay") noDisplay = ToLowerAscii(val);
                else if (key == "Hidden") hidden = ToLowerAscii(val);
                else if (key == "X-Flatpak" && xFlatpak.empty()) xFlatpak = val;
                else if (key == "X-SnapInstanceName" && xSnapInstance.empty()) xSnapInstance = val;
            }

            if (noDisplay == "true" || hidden == "true" || name.empty()) return false;
            if (!typeVal.empty() && typeVal != "Application") return false;

            out.desktopPath = path;
            out.stem = fs::path(path).stem().string();
            out.name = name;
            out.execLine = execVal;
            out.icon = icon;

            // Detect Flatpak
            if (!xFlatpak.empty() || path.find("/flatpak/exports/share/applications/") != std::string::npos) {
                out.isFlatpak = true;
                out.flatpakId = !xFlatpak.empty() ? xFlatpak : out.stem;
            }

            // Tokenize Exec to find binary or Flatpak/Snap launcher
            std::vector<std::string> tokens = TokenizeExec(execVal);
            size_t idx = 0;
            if (idx < tokens.size() && (tokens[idx] == "env" || fs::path(tokens[idx]).filename() == "env")) {
                ++idx;
                while (idx < tokens.size() && tokens[idx].find('=') != std::string::npos) ++idx;
            }
            if (idx < tokens.size()) {
                const std::string cmdBase = fs::path(tokens[idx]).filename().string();
                if (!out.isFlatpak && cmdBase == "flatpak" && idx + 2 < tokens.size() && tokens[idx + 1] == "run") {
                    for (size_t j = idx + 2; j < tokens.size(); ++j) {
                        if (!tokens[j].empty() && tokens[j][0] != '-') {
                            out.isFlatpak = true;
                            out.flatpakId = tokens[j];
                            break;
                        }
                    }
                } else if (tokens[idx].rfind("/snap/bin/", 0) == 0 ||
                           !xSnapInstance.empty() ||
                           path.find("/snapd/desktop/applications/") != std::string::npos) {
                    out.isSnap = true;
                    if (!xSnapInstance.empty()) {
                        out.snapName = xSnapInstance;
                    } else if (tokens[idx].rfind("/snap/bin/", 0) == 0) {
                        std::string binName = fs::path(tokens[idx]).filename().string();
                        auto dot = binName.find('.');
                        out.snapName = (dot != std::string::npos) ? binName.substr(0, dot) : binName;
                    } else {
                        auto under = out.stem.find('_');
                        out.snapName = (under != std::string::npos) ? out.stem.substr(0, under) : out.stem;
                    }
                }
                if (!out.isFlatpak && !out.isSnap) {
                    out.resolvedExe = ResolveExecutableInPath(tokens[idx]);
                }
            }

            return true;
        }
    };

    std::unique_ptr<IAppScanner> IAppScanner::CreatePlatformScanner() {
        return std::make_unique<LinuxAppScanner>();
    }

} // namespace ZeroCore

#endif
