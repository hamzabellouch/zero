#include "../leftover_cleaner.h"

#if defined(__linux__) || !defined(_WIN32) && !defined(__APPLE__)

#include <filesystem>
#include <vector>
#include <string>
#include <unordered_set>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <unistd.h>
#include <pwd.h>

namespace fs = std::filesystem;

namespace ZeroCore {

    namespace {
        std::string ToLowerAscii(std::string s) {
            std::transform(s.begin(), s.end(), s.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }

        std::string CompactAlphaNum(const std::string& s) {
            std::string out;
            out.reserve(s.size());
            for (unsigned char c : s) {
                if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
            }
            return out;
        }

        bool IsBoundaryChar(char c) {
            return c == '-' || c == '_' || c == '.' || c == ' ';
        }

        bool IsGenericStopword(const std::string& lower) {
            static const std::unordered_set<std::string> kWords = {
                "app", "apps", "application", "audio", "browser", "cache", "client",
                "cleaner", "code", "config", "data", "desktop", "editor", "files",
                "font", "fonts", "game", "games", "gnome", "help", "home", "icon",
                "icons", "launcher", "linux", "local", "mail", "manager", "maps",
                "media", "menu", "monitor", "music", "news", "notes", "office",
                "photos", "player", "server", "settings", "share", "shell", "snap",
                "studio", "system", "terminal", "text", "theme", "themes", "tool",
                "tools", "trash", "update", "updater", "utils", "video", "viewer",
                "web", "zero"
            };
            return kWords.count(lower) > 0;
        }

        bool IsProtectedBaseName(const std::string& lowerFn) {
            static const std::unordered_set<std::string> kProtected = {
                "autostart", "dconf", "dbus", "dbus-1", "fontconfig", "glib-2.0",
                "gtk-2.0", "gtk-3.0", "gtk-4.0", "ibus", "icons", "kdedefaults",
                "keyrings", "menus", "mime", "pipewire", "pulse", "qt5ct", "qt6ct",
                "session", "systemd", "themes", "thumbnails", "trash", "user-dirs.dirs",
                "user-dirs.locale", "applications", "flatpak", "snapd", "xorg"
            };
            return kProtected.count(lowerFn) > 0;
        }

        std::string GetHomeDir() {
            const char* home = std::getenv("HOME");
            if (home && home[0] != '\0') return home;
            struct passwd* pw = getpwuid(getuid());
            return (pw && pw->pw_dir) ? std::string(pw->pw_dir) : std::string();
        }

        std::string StripDesktopPrefix(const std::string& id) {
            const std::string prefix = "desktop:";
            if (id.rfind(prefix, 0) == 0) return id.substr(prefix.size());
            return id;
        }

        bool MatchesAppEntry(const std::string& entryName,
                             const std::string& lowerAppName,
                             const std::string& compactAppName,
                             const std::string& lowerAppId) {
            std::string lowerFn = ToLowerAscii(entryName);
            if (lowerFn.empty() || IsProtectedBaseName(lowerFn)) return false;

            // Exact matches against bundle/package ID or display name
            if (!lowerAppId.empty() && lowerFn == lowerAppId) return true;
            if (!lowerAppName.empty() && lowerFn == lowerAppName) return true;

            // Dotted reverse-DNS prefix match for Flatpak/app IDs (e.g. org.foo.Bar.*)
            if (lowerAppId.size() >= 6 && lowerAppId.find('.') != std::string::npos &&
                lowerFn.rfind(lowerAppId, 0) == 0 && lowerFn.size() > lowerAppId.size() &&
                IsBoundaryChar(lowerFn[lowerAppId.size()])) {
                return true;
            }

            // Compact alphanumeric exact match (e.g. "Visual Studio Code" vs "visualstudiocode")
            if (compactAppName.size() >= 5 && !IsGenericStopword(lowerAppName)) {
                if (CompactAlphaNum(lowerFn) == compactAppName) return true;
            }

            // Token-boundary prefix match only for sufficiently specific non-generic identifiers
            if (lowerAppId.size() >= 4 && !IsGenericStopword(lowerAppId)) {
                if (lowerFn.rfind(lowerAppId, 0) == 0 && lowerFn.size() > lowerAppId.size() &&
                    IsBoundaryChar(lowerFn[lowerAppId.size()])) {
                    return true;
                }
            }
            if (lowerAppName.size() >= 4 && !IsGenericStopword(lowerAppName)) {
                if (lowerFn.rfind(lowerAppName, 0) == 0 && lowerFn.size() > lowerAppName.size() &&
                    IsBoundaryChar(lowerFn[lowerAppName.size()])) {
                    return true;
                }
            }

            return false;
        }
    }

    class LinuxLeftoverCleaner : public ILeftoverCleaner {
    public:
        std::vector<LeftoverItem> ScanLeftovers(const AppInfo& app) override {
            std::vector<LeftoverItem> leftovers;
            if (app.displayName.empty() && app.id.empty()) return leftovers;

            const std::string home = GetHomeDir();
            if (home.empty()) return leftovers;

            std::string lowerAppName = ToLowerAscii(WstringToUtf8(app.displayName));
            std::string compactAppName = CompactAlphaNum(lowerAppName);
            std::string lowerAppId = ToLowerAscii(StripDesktopPrefix(app.id));

            std::vector<std::pair<std::string, std::wstring>> baseScanDirs = {
                { home + "/.config",                   L"Leftover Configuration" },
                { home + "/.local/share",              L"Leftover Application Data" },
                { home + "/.local/state",              L"Leftover State Data" },
                { home + "/.cache",                    L"Leftover Cache" },
                { home + "/.var/app",                  L"Leftover Flatpak Data" },
                { home + "/snap",                      L"Leftover Snap Data" },
                { home + "/.local/share/applications", L"Leftover Desktop Entry" }
            };

            std::unordered_set<std::string> seenPaths;
            for (const auto& baseEntry : baseScanDirs) {
                const std::string& base = baseEntry.first;
                std::error_code ec;
                if (!fs::exists(base, ec) || !fs::is_directory(base, ec)) continue;

                for (fs::directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
                     !ec && it != end; it.increment(ec)) {
                    std::error_code entryEc;
                    std::string fn = it->path().filename().string();
                    std::string matchTarget = fn;
                    if (baseEntry.second == L"Leftover Desktop Entry") {
                        if (ToLowerAscii(it->path().extension().string()) != ".desktop") continue;
                        matchTarget = it->path().stem().string();
                    }
                    if (!MatchesAppEntry(matchTarget, lowerAppName, compactAppName, lowerAppId)) continue;

                    std::string fullPath = it->path().string();
                    if (!seenPaths.insert(fullPath).second) continue;

                    LeftoverItem item;
                    bool isDir = it->is_directory(entryEc);
                    item.type = isDir ? LeftoverType::Folder : LeftoverType::File;
                    item.path = Utf8ToWstring(fullPath);
                    item.detail = baseEntry.second;
                    item.selected = true;

                    if (isDir) {
                        item.sizeBytes = ComputeDirSize(it->path());
                    } else if (it->is_regular_file(entryEc)) {
                        uint64_t sz = it->file_size(entryEc);
                        item.sizeBytes = entryEc ? 0 : sz;
                    }
                    leftovers.push_back(std::move(item));
                }
            }

            return leftovers;
        }

        bool CleanItems(const std::vector<LeftoverItem>& items, std::string& errorMsg) override {
            const std::string home = GetHomeDir();
            if (home.empty()) {
                errorMsg = "Could not determine user home directory.";
                return false;
            }
            std::unordered_set<std::string> protectedDirs = {
                home,
                home + "/.config",
                home + "/.local",
                home + "/.local/share",
                home + "/.local/share/applications",
                home + "/.local/state",
                home + "/.cache",
                home + "/.var",
                home + "/.var/app",
                home + "/snap"
            };

            bool allSuccess = true;
            for (const auto& item : items) {
                if (!item.selected) continue;
                std::string path = WstringToUtf8(item.path);
                if (path.empty() || path.rfind(home + "/", 0) != 0 || protectedDirs.count(path)) {
                    allSuccess = false;
                    errorMsg += "Skipped protected path: " + path + "\n";
                    continue;
                }
                std::error_code ec;
                if (fs::exists(path, ec)) {
                    fs::remove_all(path, ec);
                    if (ec) {
                        allSuccess = false;
                        errorMsg += "Failed to remove " + path + ": " + ec.message() + "\n";
                    }
                }
            }
            return allSuccess;
        }

    private:
        uint64_t ComputeDirSize(const fs::path& p) {
            uint64_t total = 0;
            std::error_code ec;
            for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end;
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
    };

    std::unique_ptr<ILeftoverCleaner> ILeftoverCleaner::CreatePlatformCleaner() {
        return std::make_unique<LinuxLeftoverCleaner>();
    }

} // namespace ZeroCore

#endif
