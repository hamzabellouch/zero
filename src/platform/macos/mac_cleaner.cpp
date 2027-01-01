#include "../leftover_cleaner.h"

#if defined(__APPLE__)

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
                "app", "apps", "application", "apple", "audio", "browser", "cache",
                "client", "cleaner", "code", "config", "data", "desktop", "editor",
                "files", "finder", "font", "fonts", "game", "games", "help", "home",
                "icon", "icons", "launcher", "macos", "mail", "manager", "maps",
                "media", "monitor", "music", "news", "notes", "office", "photos",
                "player", "server", "settings", "shell", "studio", "system",
                "terminal", "text", "tool", "tools", "trash", "update", "updater",
                "utils", "video", "viewer", "web", "zero"
            };
            return kWords.count(lower) > 0;
        }

        std::string GetHomeDir() {
            const char* home = std::getenv("HOME");
            if (home && home[0] != '\0') return home;
            struct passwd* pw = getpwuid(getuid());
            return (pw && pw->pw_dir) ? std::string(pw->pw_dir) : std::string();
        }

        std::string StripKnownSuffix(std::string lowerFn) {
            const std::vector<std::string> suffixes = {
                ".plist", ".savedstate", ".binarycookies", ".sfl2", ".sfl3", ".sfl4"
            };
            for (const auto& sfx : suffixes) {
                if (lowerFn.size() > sfx.size() &&
                    lowerFn.compare(lowerFn.size() - sfx.size(), sfx.size(), sfx) == 0) {
                    return lowerFn.substr(0, lowerFn.size() - sfx.size());
                }
            }
            return lowerFn;
        }

        bool MatchesMacEntry(const std::string& entryName,
                             const std::string& lowerAppName,
                             const std::string& compactAppName,
                             const std::string& lowerBundleId) {
            std::string lowerFn = ToLowerAscii(entryName);
            if (lowerFn.empty()) return false;
            std::string stem = StripKnownSuffix(lowerFn);

            // Never match system Apple entries unless targeting that exact Apple bundle ID
            if (stem.rfind("com.apple.", 0) == 0) {
                return (!lowerBundleId.empty() && stem == lowerBundleId);
            }

            // 1. Exact bundle identifier match (e.g. com.google.Chrome.plist, ~/Library/Containers/com.google.Chrome)
            if (!lowerBundleId.empty() && lowerBundleId.find('.') != std::string::npos) {
                if (stem == lowerBundleId) return true;
                if (stem.rfind(lowerBundleId, 0) == 0 && stem.size() > lowerBundleId.size() &&
                    IsBoundaryChar(stem[lowerBundleId.size()])) {
                    return true;
                }
            }

            // 2. Exact display name match
            if (!lowerAppName.empty() && stem == lowerAppName) return true;

            // 3. Compact alphanumeric exact match (for names >= 5 chars)
            if (compactAppName.size() >= 5 && !IsGenericStopword(lowerAppName)) {
                if (CompactAlphaNum(stem) == compactAppName) return true;
            }

            // 4. Token-boundary prefix match only for specific non-generic names (>= 4 chars)
            if (lowerAppName.size() >= 4 && !IsGenericStopword(lowerAppName)) {
                if (stem.rfind(lowerAppName, 0) == 0 && stem.size() > lowerAppName.size() &&
                    IsBoundaryChar(stem[lowerAppName.size()])) {
                    return true;
                }
            }

            return false;
        }
    }

    class MacLeftoverCleaner : public ILeftoverCleaner {
    public:
        std::vector<LeftoverItem> ScanLeftovers(const AppInfo& app) override {
            std::vector<LeftoverItem> leftovers;
            if (app.displayName.empty() && app.id.empty()) return leftovers;

            const std::string home = GetHomeDir();
            if (home.empty()) return leftovers;

            std::string lowerAppName = ToLowerAscii(WstringToUtf8(app.displayName));
            std::string compactAppName = CompactAlphaNum(lowerAppName);
            std::string lowerBundleId = ToLowerAscii(app.id);

            std::string libDir = home + "/Library";
            std::vector<std::pair<std::string, std::wstring>> searchLocations = {
                { libDir + "/Application Support",     L"Application Support Data" },
                { libDir + "/Caches",                  L"Cache Directory" },
                { libDir + "/Preferences",             L"Preferences / Plist" },
                { libDir + "/Saved Application State", L"Saved Application State" },
                { libDir + "/Logs",                    L"Application Logs" },
                { libDir + "/Containers",              L"Sandbox Container" },
                { libDir + "/Group Containers",        L"Shared Group Container" },
                { libDir + "/WebKit",                  L"WebKit Data" },
                { libDir + "/HTTPStorages",            L"HTTP Storage Data" },
                { libDir + "/LaunchAgents",            L"Launch Agent" },
                { libDir + "/Cookies",                 L"Cookies Data" },
                { libDir + "/Application Scripts",     L"Application Scripts" }
            };

            std::unordered_set<std::string> seenPaths;
            for (const auto& locEntry : searchLocations) {
                const std::string& loc = locEntry.first;
                std::error_code ec;
                if (!fs::exists(loc, ec) || !fs::is_directory(loc, ec)) continue;

                for (fs::directory_iterator it(loc, fs::directory_options::skip_permission_denied, ec), end;
                     !ec && it != end; it.increment(ec)) {
                    std::error_code entryEc;
                    std::string fn = it->path().filename().string();
                    if (!MatchesMacEntry(fn, lowerAppName, compactAppName, lowerBundleId)) continue;

                    std::string fullPath = it->path().string();
                    if (!seenPaths.insert(fullPath).second) continue;

                    LeftoverItem item;
                    bool isDir = it->is_directory(entryEc);
                    item.type = isDir ? LeftoverType::Folder : LeftoverType::File;
                    item.path = Utf8ToWstring(fullPath);
                    item.detail = locEntry.second;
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
            const std::string libDir = home + "/Library";
            std::unordered_set<std::string> protectedDirs = {
                home,
                libDir,
                libDir + "/Application Support",
                libDir + "/Caches",
                libDir + "/Preferences",
                libDir + "/Saved Application State",
                libDir + "/Logs",
                libDir + "/Containers",
                libDir + "/Group Containers",
                libDir + "/WebKit",
                libDir + "/HTTPStorages",
                libDir + "/LaunchAgents",
                libDir + "/Cookies",
                libDir + "/Application Scripts"
            };

            bool allSuccess = true;
            for (const auto& item : items) {
                if (!item.selected) continue;
                std::string path = WstringToUtf8(item.path);
                if (path.empty() || path.rfind(libDir + "/", 0) != 0 || protectedDirs.count(path)) {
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
        return std::make_unique<MacLeftoverCleaner>();
    }

} // namespace ZeroCore

#endif
