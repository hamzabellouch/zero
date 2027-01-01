#include "../app_scanner.h"

#if defined(__APPLE__)

#include <CoreFoundation/CoreFoundation.h>
#include <libproc.h>
#include <filesystem>
#include <vector>
#include <string>
#include <unordered_set>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <thread>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <pwd.h>

namespace fs = std::filesystem;

namespace ZeroCore {

    namespace {
        std::string CFStringToUtf8(CFStringRef ref) {
            if (!ref) return "";
            const char* cstr = CFStringGetCStringPtr(ref, kCFStringEncodingUTF8);
            if (cstr) return std::string(cstr);
            CFIndex length = CFStringGetLength(ref);
            CFIndex maxSize = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
            std::vector<char> buffer(static_cast<size_t>(maxSize), 0);
            if (CFStringGetCString(ref, buffer.data(), maxSize, kCFStringEncodingUTF8)) {
                return std::string(buffer.data());
            }
            return "";
        }

        std::string GetDictString(CFDictionaryRef dict, CFStringRef key) {
            if (!dict || !key) return "";
            CFTypeRef val = CFDictionaryGetValue(dict, key);
            if (!val || CFGetTypeID(val) != CFStringGetTypeID()) return "";
            return CFStringToUtf8(static_cast<CFStringRef>(val));
        }

        struct PlistInfo {
            std::string displayName;
            std::string bundleName;
            std::string bundleId;
            std::string version;
            std::string iconFile;
        };

        bool ReadInfoPlist(const fs::path& plistPath, PlistInfo& out) {
            std::error_code ec;
            if (!fs::exists(plistPath, ec) || !fs::is_regular_file(plistPath, ec)) return false;

            std::string pStr = plistPath.string();
            CFURLRef fileUrl = CFURLCreateFromFileSystemRepresentation(
                kCFAllocatorDefault,
                reinterpret_cast<const UInt8*>(pStr.c_str()),
                static_cast<CFIndex>(pStr.size()),
                false
            );
            if (!fileUrl) return false;

            CFReadStreamRef stream = CFReadStreamCreateWithFile(kCFAllocatorDefault, fileUrl);
            CFRelease(fileUrl);
            if (!stream) return false;

            if (!CFReadStreamOpen(stream)) {
                CFRelease(stream);
                return false;
            }

            CFPropertyListFormat fmt = kCFPropertyListXMLFormat_v1_0;
            CFErrorRef err = nullptr;
            CFPropertyListRef plist = CFPropertyListCreateWithStream(
                kCFAllocatorDefault, stream, 0, kCFPropertyListImmutable, &fmt, &err
            );
            CFReadStreamClose(stream);
            CFRelease(stream);
            if (err) CFRelease(err);

            if (!plist) return false;
            bool ok = false;
            if (CFGetTypeID(plist) == CFDictionaryGetTypeID()) {
                CFDictionaryRef dict = static_cast<CFDictionaryRef>(plist);
                out.displayName = GetDictString(dict, CFSTR("CFBundleDisplayName"));
                out.bundleName = GetDictString(dict, CFSTR("CFBundleName"));
                out.bundleId = GetDictString(dict, CFSTR("CFBundleIdentifier"));
                out.version = GetDictString(dict, CFSTR("CFBundleShortVersionString"));
                if (out.version.empty()) {
                    out.version = GetDictString(dict, CFSTR("CFBundleVersion"));
                }
                out.iconFile = GetDictString(dict, CFSTR("CFBundleIconFile"));
                ok = true;
            }
            CFRelease(plist);
            return ok;
        }

        uint64_t ComputeBundleSize(const fs::path& bundlePath) {
            uint64_t total = 0;
            std::error_code ec;
            for (fs::recursive_directory_iterator it(bundlePath, fs::directory_options::skip_permission_denied, ec), end;
                 !ec && it != end; it.increment(ec)) {
                std::error_code entryEc;
                if (it->is_symlink(entryEc)) continue;
                if (it->is_regular_file(entryEc)) {
                    uint64_t sz = it->file_size(entryEc);
                    if (!entryEc) total += sz;
                }
            }
            return total;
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

        bool IsProtectedSystemApp(const std::string& path) {
            return path.rfind("/System/", 0) == 0 || path == "/System";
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

        void FillBundleDate(const std::string& bundlePath, AppInfo& info) {
            struct stat st{};
            if (stat(bundlePath.c_str(), &st) != 0) return;
            time_t t = (st.st_birthtimespec.tv_sec > 0) ? st.st_birthtimespec.tv_sec : st.st_mtime;
            struct tm tmBuf{};
            if (!localtime_r(&t, &tmBuf)) return;
            char dateBuf[32];
            std::snprintf(dateBuf, sizeof(dateBuf), "%04d-%02d-%02d",
                          tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday);
            info.installDate = Utf8ToWstring(dateBuf);
            info.installDateSortKey = static_cast<uint64_t>(tmBuf.tm_year + 1900) * 10000ULL +
                                      static_cast<uint64_t>(tmBuf.tm_mon + 1) * 100ULL +
                                      static_cast<uint64_t>(tmBuf.tm_mday);
        }

        std::string ResolveBundleIconPath(const fs::path& appBundlePath, const std::string& iconFile) {
            fs::path resDir = appBundlePath / "Contents" / "Resources";
            std::error_code ec;
            if (!fs::exists(resDir, ec) || !fs::is_directory(resDir, ec)) return "";

            if (!iconFile.empty()) {
                fs::path candidate = resDir / iconFile;
                if (fs::exists(candidate, ec) && fs::is_regular_file(candidate, ec)) {
                    return candidate.string();
                }
                if (candidate.extension().empty()) {
                    candidate.replace_extension(".icns");
                    if (fs::exists(candidate, ec) && fs::is_regular_file(candidate, ec)) {
                        return candidate.string();
                    }
                }
            }

            // Fallback: pick first .icns directly inside Contents/Resources
            for (fs::directory_iterator it(resDir, fs::directory_options::skip_permission_denied, ec), end;
                 !ec && it != end; it.increment(ec)) {
                std::error_code entryEc;
                if (it->is_regular_file(entryEc) && it->path().extension() == ".icns") {
                    return it->path().string();
                }
            }
            return "";
        }
    }

    class MacAppScanner : public IAppScanner {
    public:
        std::vector<AppInfo> EnumerateDesktopApps() override {
            std::vector<AppInfo> apps;
            std::vector<std::string> searchDirs = {
                "/Applications",
                "/Applications/Utilities",
                "/System/Applications",
                "/System/Applications/Utilities"
            };

            const char* home = std::getenv("HOME");
            if (!home || home[0] == '\0') {
                struct passwd* pw = getpwuid(getuid());
                if (pw && pw->pw_dir) home = pw->pw_dir;
            }
            if (home && home[0] != '\0') {
                searchDirs.push_back(std::string(home) + "/Applications");
            }

            std::unordered_set<std::string> seenBundles;
            for (const auto& dir : searchDirs) {
                std::error_code ec;
                if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) continue;

                for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
                     !ec && it != end; it.increment(ec)) {
                    std::error_code entryEc;
                    if (!it->is_directory(entryEc) || it->path().extension() != ".app") continue;

                    std::string canon = fs::weakly_canonical(it->path(), entryEc).string();
                    if (entryEc) canon = it->path().string();
                    if (!seenBundles.insert(canon).second) continue;

                    AppInfo info;
                    if (ParseAppBundle(it->path(), info)) {
                        apps.push_back(std::move(info));
                    }
                }
            }

            return apps;
        }

        std::vector<AppInfo> EnumerateStorePackages() override {
            std::vector<AppInfo> packages;

            std::vector<std::string> brewCaskDirs = {
                "/opt/homebrew/Caskroom",
                "/usr/local/Caskroom"
            };

            for (const auto& caskDir : brewCaskDirs) {
                std::error_code ec;
                if (!fs::exists(caskDir, ec) || !fs::is_directory(caskDir, ec)) continue;
                for (fs::directory_iterator it(caskDir, fs::directory_options::skip_permission_denied, ec), end;
                     !ec && it != end; it.increment(ec)) {
                    std::error_code entryEc;
                    if (!it->is_directory(entryEc)) continue;
                    std::string caskName = it->path().filename().string();
                    AppInfo info;
                    info.id = caskName;
                    info.displayName = Utf8ToWstring(caskName);
                    info.publisher = L"Homebrew Cask";
                    info.type = AppType::SystemPackage;
                    packages.push_back(std::move(info));
                }
            }

            return packages;
        }

        std::string FindBrewExecutable() {
            std::error_code ec;
            if (fs::exists("/opt/homebrew/bin/brew", ec)) return "/opt/homebrew/bin/brew";
            if (fs::exists("/usr/local/bin/brew", ec)) return "/usr/local/bin/brew";
            return "brew";
        }

        void TerminateAppProcessesUnderPath(const std::string& appPath) {
            if (appPath.empty() || IsProtectedSystemApp(appPath)) return;
            std::string prefix = appPath;
            if (prefix.back() != '/') prefix.push_back('/');

            const pid_t selfPid = getpid();
            int estimated = proc_listallpids(nullptr, 0);
            if (estimated <= 0) return;
            std::vector<pid_t> pids(static_cast<size_t>(estimated) + 64, 0);
            int bytes = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
            if (bytes <= 0) return;
            int count = bytes / static_cast<int>(sizeof(pid_t));

            std::vector<pid_t> targets;
            char pathBuf[PROC_PIDPATHINFO_MAXSIZE];
            for (int i = 0; i < count; ++i) {
                pid_t pid = pids[i];
                if (pid <= 1 || pid == selfPid) continue;
                int len = proc_pidpath(pid, pathBuf, sizeof(pathBuf));
                if (len > 0) {
                    std::string procPath(pathBuf, static_cast<size_t>(len));
                    if (procPath.rfind(prefix, 0) == 0) {
                        targets.push_back(pid);
                    }
                }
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

        bool IsSafeAdminRemovalPath(const std::string& appPath) {
            if (appPath.empty() || IsProtectedSystemApp(appPath)) return false;
            if (appPath.size() < 6 || appPath.compare(appPath.size() - 4, 4, ".app") != 0) return false;
            if (appPath.rfind("/Applications/", 0) == 0) return true;
            const char* home = std::getenv("HOME");
            if (home && home[0] != '\0') {
                std::string userApps = std::string(home) + "/Applications/";
                if (appPath.rfind(userApps, 0) == 0) return true;
            }
            return false;
        }

        bool RemoveAppWithAdminPrivileges(const std::string& appPath) {
            if (!IsSafeAdminRemovalPath(appPath)) return false;
            return RunArgs({
                "osascript", "-e",
                "on run argv\ndo shell script \"/bin/rm -rf -- \" & quoted form of (item 1 of argv) with administrator privileges\nend run",
                appPath
            });
        }

        bool LaunchUninstall(const AppInfo& app, std::string& errorMsg) override {
            std::string appPath = WstringToUtf8(app.installLocation);
            if (IsProtectedSystemApp(appPath)) {
                errorMsg = "macOS system applications are protected and cannot be uninstalled.";
                return false;
            }

            if (app.type == AppType::SystemPackage && app.publisher == L"Homebrew Cask") {
                if (app.id.empty() || app.id[0] == '-') {
                    errorMsg = "Invalid Homebrew Cask identifier.";
                    return false;
                }
                if (RunArgs({FindBrewExecutable(), "uninstall", "--cask", app.id})) return true;
                errorMsg = "Homebrew failed to uninstall cask '" + app.id + "'.";
                return false;
            }

            std::error_code ec;
            if (!appPath.empty() && fs::exists(appPath, ec)) {
                bool trashed = RunArgs({
                    "osascript", "-e",
                    "on run argv\ntell application \"Finder\" to delete POSIX file (item 1 of argv)\nend run",
                    appPath
                });
                if (!trashed) {
                    errorMsg = "Could not move application to Trash. Please grant Finder Automation permission or use Force Removal.";
                    return false;
                }
                return true;
            }

            errorMsg = "Application path does not exist.";
            return false;
        }

        bool ForceRemove(const AppInfo& app, std::string& errorMsg) override {
            std::string appPath = WstringToUtf8(app.installLocation);
            if (IsProtectedSystemApp(appPath)) {
                errorMsg = "macOS system applications are protected and cannot be removed.";
                return false;
            }

            if (app.type == AppType::SystemPackage && app.publisher == L"Homebrew Cask") {
                if (app.id.empty() || app.id[0] == '-') {
                    errorMsg = "Invalid Homebrew Cask identifier.";
                    return false;
                }
                const std::string brew = FindBrewExecutable();
                if (RunArgs({brew, "uninstall", "--cask", "--zap", app.id})) return true;
                if (RunArgs({brew, "uninstall", "--cask", app.id})) return true;
                errorMsg = "Homebrew failed to force-uninstall cask '" + app.id + "'.";
                return false;
            }

            std::error_code ec;
            if (!appPath.empty() && fs::exists(appPath, ec)) {
                TerminateAppProcessesUnderPath(appPath);
                fs::remove_all(appPath, ec);
                std::error_code existsEc;
                if (!fs::exists(appPath, existsEc)) {
                    return true;
                }
                if (ec == std::errc::permission_denied || ec == std::errc::operation_not_permitted) {
                    if (RemoveAppWithAdminPrivileges(appPath)) {
                        return true;
                    }
                }
                errorMsg = "Failed to remove application: " + ec.message();
                return false;
            }
            errorMsg = "Application path does not exist.";
            return false;
        }

    private:
        bool ParseAppBundle(const fs::path& appBundlePath, AppInfo& outInfo) {
            std::string appStem = appBundlePath.stem().string();
            std::string pStr = appBundlePath.string();

            outInfo.id = appStem;
            outInfo.displayName = Utf8ToWstring(appStem);
            outInfo.installLocation = Utf8ToWstring(pStr);
            outInfo.type = AppType::Desktop;

            PlistInfo plist;
            if (ReadInfoPlist(appBundlePath / "Contents" / "Info.plist", plist)) {
                if (!plist.displayName.empty()) {
                    outInfo.displayName = Utf8ToWstring(plist.displayName);
                } else if (!plist.bundleName.empty()) {
                    outInfo.displayName = Utf8ToWstring(plist.bundleName);
                }
                if (!plist.bundleId.empty()) {
                    outInfo.id = plist.bundleId;
                }
                if (!plist.version.empty()) {
                    outInfo.version = Utf8ToWstring(plist.version);
                }
                std::string iconPath = ResolveBundleIconPath(appBundlePath, plist.iconFile);
                if (!iconPath.empty()) {
                    outInfo.iconPath = Utf8ToWstring(iconPath);
                }
            } else {
                std::string iconPath = ResolveBundleIconPath(appBundlePath, "");
                if (!iconPath.empty()) {
                    outInfo.iconPath = Utf8ToWstring(iconPath);
                }
            }

            uint64_t sizeBytes = ComputeBundleSize(appBundlePath);
            if (sizeBytes > 0) {
                outInfo.estimatedSizeBytes = sizeBytes;
                outInfo.sizeFormatted = Utf8ToWstring(FormatSizeBytes(sizeBytes));
            }
            FillBundleDate(pStr, outInfo);
            return true;
        }
    };

    std::unique_ptr<IAppScanner> IAppScanner::CreatePlatformScanner() {
        return std::make_unique<MacAppScanner>();
    }

} // namespace ZeroCore

#endif
