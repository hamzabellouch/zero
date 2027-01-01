#include "cleaner.h"
#include <filesystem>
#include <shlobj.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <winsvc.h>
#include <algorithm>
#include <regex>
#include <cwctype>
#include <sstream>
#include <unordered_set>

#pragma comment(lib, "shell32.lib")

namespace fs = std::filesystem;

namespace {
    std::wstring ToLower(const std::wstring& str) {
        std::wstring out = str;
        std::transform(out.begin(), out.end(), out.begin(), ::towlower);
        return out;
    }

    void Trim(std::wstring& s) {
        size_t start = s.find_first_not_of(L" \t\r\n");
        if (start == std::wstring::npos) {
            s.clear();
            return;
        }
        size_t end = s.find_last_not_of(L" \t\r\n");
        s = s.substr(start, end - start + 1);
    }

    // Critical system keywords, directories, and protected roots that must NEVER be touched
    const std::vector<std::wstring> G_PROTECTED_NAMES = {
        L"windows", L"microsoft", L"system32", L"syswow64", L"winsxs",
        L"system volume information", L"recovery", L"$recycle.bin",
        L"appdata", L"local", L"locallow", L"roaming", L"program files",
        L"program files (x86)", L"programdata", L"users", L"default",
        L"all users", L"public", L"desktop", L"documents", L"downloads",
        L"pictures", L"music", L"videos", L"common files", L"windowsapps",
        L"internet explorer", L"windows nt", L"windows defender",
        L"windowspowershell", L"dotnet", L"directx", L"intel", L"amd",
        L"nvidia", L"realtek", L"driver", L"drivers", L"driverstore",
        L"classes", L"policies", L"registeredapplications", L"temp", L"tmp",
        L"microsoft shared", L"windows security", L"bonjour", L"hyper-v",
        L"edge", L"onedrive", L"catroot", L"catroot2", L"installer",
        L"package cache", L"servicing", L"assembly", L"boot", L"efi",
        L"config.msi", L"msocache", L"fonts", L"cursors", L"media",
        L"prefetch", L"minidump", L"tasks", L"start menu", L"startup",
        L"wow6432node", L"clients"
    };

    // Shared top-level vendor roots that must NEVER be deleted directly as a whole folder
    const std::vector<std::wstring> G_SHARED_VENDOR_ROOTS = {
        L"adobe", L"google", L"apple", L"apple computer", L"oracle",
        L"mozilla", L"valve", L"steam", L"epic games", L"electronic arts",
        L"ea games", L"ubisoft", L"battle.net", L"blizzard", L"gog galaxy",
        L"jetbrains", L"autodesk", L"vmware", L"corsair", L"logitech",
        L"razer", L"steelseries", L"dell", L"hp", L"lenovo", L"asus", L"msi"
    };

    // Stop-words that should never be used as standalone keywords
    const std::vector<std::wstring> G_STOP_WORDS = {
        L"the", L"app", L"tool", L"tools", L"free", L"open", L"visual",
        L"total", L"universal", L"fast", L"super", L"media", L"player",
        L"client", L"server", L"suite", L"pro", L"plus", L"installer",
        L"setup", L"update", L"manager", L"studio", L"desktop", L"helper"
    };

    const std::unordered_set<std::wstring>& GetProtectedNameSet() {
        static const std::unordered_set<std::wstring> s(G_PROTECTED_NAMES.begin(), G_PROTECTED_NAMES.end());
        return s;
    }

    const std::unordered_set<std::wstring>& GetSharedVendorSet() {
        static const std::unordered_set<std::wstring> s(G_SHARED_VENDOR_ROOTS.begin(), G_SHARED_VENDOR_ROOTS.end());
        return s;
    }

    const std::unordered_set<std::wstring>& GetStopWordSet() {
        static const std::unordered_set<std::wstring> s(G_STOP_WORDS.begin(), G_STOP_WORDS.end());
        return s;
    }

    const std::wstring& GetCachedUserProfileLower() {
        static const std::wstring cached = []() {
            wchar_t userProfile[MAX_PATH] = { 0 };
            if (GetEnvironmentVariableW(L"USERPROFILE", userProfile, MAX_PATH) > 0) {
                return ToLower(userProfile);
            }
            return std::wstring();
        }();
        return cached;
    }
}

bool Cleaner::IsSafeToScanOrDelete(const std::wstring& pathOrName) {
    std::wstring lower = ToLower(pathOrName);
    Trim(lower);

    if (lower.empty()) {
        return false;
    }

    // 1. Prohibit drive roots like C:\ or C:
    if (lower.length() <= 3 && lower[1] == L':') {
        return false;
    }

    // 2. Prohibit protected names and shared vendor roots directly (O(1) lookup)
    const auto& protectedSet = GetProtectedNameSet();
    const auto& vendorSet = GetSharedVendorSet();
    if (protectedSet.count(lower) > 0 || vendorSet.count(lower) > 0) {
        return false;
    }

    // 3. Prohibit UserProfile root (e.g. C:\Users\<Username>)
    const std::wstring& userProfile = GetCachedUserProfileLower();
    if (!userProfile.empty() && lower == userProfile) {
        return false;
    }

    // 4. Check final path component
    size_t lastSep = lower.find_last_of(L"\\/");
    std::wstring filename = (lastSep != std::wstring::npos) ? lower.substr(lastSep + 1) : lower;
    if (protectedSet.count(filename) > 0 || vendorSet.count(filename) > 0) {
        return false;
    }

    return true;
}

std::wstring Cleaner::NormalizeForSearch(const std::wstring& input) {
    std::wstring s = input;

    // Compiled once for fast repeated normalization during deep scans
    static const std::wregex rxVersion(L"(?:\\s+v?\\d+(?:\\.\\d+)*\\b)", std::regex_constants::icase);
    s = std::regex_replace(s, rxVersion, L"");

    static const std::wregex rxArch(L"\\s*\\((?:x64|x86|32-bit|64-bit|win32|win64)\\)", std::regex_constants::icase);
    s = std::regex_replace(s, rxArch, L"");

    static const std::wregex rxCorp(L"\\s*(LLC|Inc\\.?|Corporation|Corp\\.?|GmbH|Co\\.?|Ltd\\.?|Technologies|Software)\\s*$", std::regex_constants::icase);
    s = std::regex_replace(s, rxCorp, L"");

    Trim(s);
    return s;
}

std::vector<std::wstring> Cleaner::GenerateSearchKeywords(const InstalledApp& app) {
    std::vector<std::wstring> keywords;
    std::set<std::wstring> seen;

    auto AddKeyword = [&](const std::wstring& raw) {
        std::wstring norm = NormalizeForSearch(raw);
        std::wstring lower = ToLower(norm);
        Trim(lower);

        if (lower.length() < 3 || !IsSafeToScanOrDelete(lower)) {
            return;
        }

        // Check against stop words
        for (const auto& stopWord : G_STOP_WORDS) {
            if (lower == stopWord) return;
        }

        if (seen.find(lower) == seen.end()) {
            seen.insert(lower);
            keywords.push_back(lower);
        }
    };

    // Add normalized full name
    AddKeyword(app.displayName);

    // If app name has multiple words, add multi-word prefix if distinctive
    std::wstring normName = NormalizeForSearch(app.displayName);
    size_t firstSpace = normName.find(L' ');
    if (firstSpace != std::wstring::npos) {
        std::wstring firstWord = normName.substr(0, firstSpace);
        // Only add if it's distinctive (length >= 5 and not a vendor root or stop word)
        std::wstring lowerFirst = ToLower(firstWord);
        bool isVendor = false;
        for (const auto& v : G_SHARED_VENDOR_ROOTS) {
            if (lowerFirst == v) { isVendor = true; break; }
        }
        if (!isVendor && firstWord.length() >= 5) {
            AddKeyword(firstWord);
        }
    }

    return keywords;
}

std::vector<std::wstring> Cleaner::GenerateSiblingExclusions(const InstalledApp& targetApp, 
                                                            const std::vector<InstalledApp>& allApps) {
    std::vector<std::wstring> exclusions;
    std::set<std::wstring> seen;

    std::wstring targetNorm = ToLower(NormalizeForSearch(targetApp.displayName));
    std::wstring targetPub = ToLower(NormalizeForSearch(targetApp.publisher));

    for (const auto& otherApp : allApps) {
        // Skip self
        if (_wcsicmp(otherApp.displayName.c_str(), targetApp.displayName.c_str()) == 0) {
            continue;
        }

        std::wstring otherNorm = ToLower(NormalizeForSearch(otherApp.displayName));
        std::wstring otherPub = ToLower(NormalizeForSearch(otherApp.publisher));

        // Check if otherApp shares the same publisher or starts with targetApp name
        // (e.g. target = "Adobe", other = "Adobe Express" or "Adobe Firefly")
        bool isSibling = false;
        if (!targetPub.empty() && targetPub == otherPub) {
            isSibling = true;
        } else if (!targetNorm.empty() && otherNorm.find(targetNorm) != std::wstring::npos) {
            isSibling = true;
        }

        if (isSibling) {
            // Add full other app name as exclusion
            if (otherNorm.length() >= 3 && seen.find(otherNorm) == seen.end()) {
                seen.insert(otherNorm);
                exclusions.push_back(otherNorm);
            }

            // Extract the differential words from otherApp that are not in targetApp
            // E.g. otherApp "Adobe Express" vs targetApp "Adobe" -> extract "express"
            std::wstringstream ss(otherNorm);
            std::wstring word;
            while (ss >> word) {
                Trim(word);
                if (word.length() >= 3 && targetNorm.find(word) == std::wstring::npos) {
                    bool isStop = false;
                    for (const auto& sw : G_STOP_WORDS) {
                        if (word == sw) { isStop = true; break; }
                    }
                    if (!isStop && seen.find(word) == seen.end()) {
                        seen.insert(word);
                        exclusions.push_back(word);
                    }
                }
            }
        }
    }

    return exclusions;
}

bool Cleaner::ContainsSiblingExclusion(const std::wstring& pathOrName, 
                                      const std::vector<std::wstring>& exclusions) {
    if (exclusions.empty()) return false;
    std::wstring lower = ToLower(pathOrName);

    for (const auto& excl : exclusions) {
        if (lower == excl) return true;
        // Boundary match: contains word or separated by slash/space/dash
        size_t pos = lower.find(excl);
        if (pos != std::wstring::npos) {
            bool leftBound = (pos == 0) || !iswalnum(lower[pos - 1]);
            bool rightBound = (pos + excl.length() == lower.length()) || !iswalnum(lower[pos + excl.length()]);
            if (leftBound && rightBound) {
                return true;
            }
        }
    }
    return false;
}

uint64_t Cleaner::CalculateFolderSize(const std::wstring& folderPath) {
    uint64_t totalSize = 0;
    std::error_code ec;
    try {
        if (!fs::exists(folderPath, ec) || !fs::is_directory(folderPath, ec)) {
            return 0;
        }
        for (fs::recursive_directory_iterator it(folderPath, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::error_code entryEc;
            if (it->is_regular_file(entryEc)) {
                uint64_t sz = it->file_size(entryEc);
                if (!entryEc) {
                    totalSize += sz;
                }
            }
        }
    } catch (...) {}
    return totalSize;
}

namespace {
    bool MatchFolderName(const std::wstring& folderName, const std::vector<std::wstring>& keywords) {
        std::wstring lower = ToLower(folderName);
        for (const auto& kw : keywords) {
            // Exact match
            if (lower == kw) return true;
            // Prefix match with word boundary
            if (lower.rfind(kw + L" ", 0) == 0 || lower.rfind(kw + L"-", 0) == 0 || lower.rfind(kw + L"_", 0) == 0) {
                return true;
            }
        }
        return false;
    }
}

void Cleaner::ScanFileSystem(const std::vector<std::wstring>& keywords, 
                             const std::vector<std::wstring>& siblingExclusions,
                             const std::wstring& installLocation,
                             std::vector<LeftoverItem>& results,
                             ScanProgressCallback onProgress,
                             const std::atomic<bool>* cancelToken) {
    std::vector<std::wstring> baseFolders;

    auto QueryKnownFolder = [&](REFKNOWNFOLDERID rfid) {
        PWSTR path = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(rfid, 0, nullptr, &path))) {
            baseFolders.push_back(path);
            CoTaskMemFree(path);
        }
    };

    QueryKnownFolder(FOLDERID_ProgramData);
    QueryKnownFolder(FOLDERID_LocalAppData);
    QueryKnownFolder(FOLDERID_RoamingAppData);
    QueryKnownFolder(FOLDERID_ProgramFiles);
    QueryKnownFolder(FOLDERID_ProgramFilesX86);
    QueryKnownFolder(FOLDERID_LocalAppDataLow);

    std::set<std::wstring> addedPaths;

    // 1. Direct Install Location Check
    if (!installLocation.empty()) {
        std::error_code ec;
        if (fs::exists(installLocation, ec) && fs::is_directory(installLocation, ec)) {
            if (IsSafeToScanOrDelete(installLocation)) {
                LeftoverItem item;
                item.type = LeftoverType::Folder;
                item.displayType = L"Installation Folder";
                item.fullPath = installLocation;
                item.sizeBytes = CalculateFolderSize(installLocation);
                item.selected = true;
                results.push_back(item);
                addedPaths.insert(ToLower(installLocation));
            }
        }
    }

    // 2. Scan each base folder for matching directories
    int folderIndex = 0;
    int totalBase = static_cast<int>(baseFolders.size());

    for (const auto& base : baseFolders) {
        if (cancelToken && cancelToken->load()) return;

        folderIndex++;
        int pct = 10 + (folderIndex * 40 / (totalBase > 0 ? totalBase : 1));

        try {
            std::error_code ec;
            if (!fs::exists(base, ec) || !fs::is_directory(base, ec)) {
                continue;
            }

            for (fs::directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
                 !ec && it != end; it.increment(ec)) {
                if (cancelToken && cancelToken->load()) return;
                const auto& entry = *it;
                std::error_code entryEc;
                if (!entry.is_directory(entryEc)) continue;

                std::wstring folderName = entry.path().filename().wstring();
                std::wstring lowerFolderName = ToLower(folderName);

                // Never delete protected system folders
                bool isProtected = false;
                for (const auto& p : G_PROTECTED_NAMES) {
                    if (lowerFolderName == p) { isProtected = true; break; }
                }
                if (isProtected) continue;

                // Sibling App Protection: If folder belongs to a sibling application (e.g. Adobe Express vs Adobe), skip it!
                if (ContainsSiblingExclusion(folderName, siblingExclusions)) {
                    continue;
                }

                if (onProgress) {
                    onProgress(L"Scanning File System...", entry.path().wstring(), pct);
                }

                // Check if Level 1 folder is a shared vendor root (e.g. Adobe, Google)
                bool isSharedVendor = false;
                for (const auto& vendor : G_SHARED_VENDOR_ROOTS) {
                    if (lowerFolderName == vendor) {
                        isSharedVendor = true;
                        break;
                    }
                }

                if (!isSharedVendor && MatchFolderName(folderName, keywords)) {
                    std::wstring fullPath = entry.path().wstring();
                    if (IsSafeToScanOrDelete(fullPath) && addedPaths.find(ToLower(fullPath)) == addedPaths.end()) {
                        LeftoverItem item;
                        item.type = LeftoverType::Folder;
                        item.displayType = L"Application Data";
                        item.fullPath = fullPath;
                        item.sizeBytes = CalculateFolderSize(fullPath);
                        item.selected = true;
                        results.push_back(item);
                        addedPaths.insert(ToLower(fullPath));
                    }
                } else {
                    // If it's a vendor folder or non-matching parent, inspect Level 2 subfolders
                    std::error_code subEc;
                    for (fs::directory_iterator subIt(entry.path(), fs::directory_options::skip_permission_denied, subEc), subEnd;
                         !subEc && subIt != subEnd; subIt.increment(subEc)) {
                        if (cancelToken && cancelToken->load()) return;
                        const auto& subEntry = *subIt;
                        std::error_code subEntryEc;
                        if (!subEntry.is_directory(subEntryEc)) continue;

                        std::wstring subName = subEntry.path().filename().wstring();

                        // Sibling App Protection at Level 2
                        if (ContainsSiblingExclusion(subName, siblingExclusions)) {
                            continue;
                        }

                        if (MatchFolderName(subName, keywords)) {
                            std::wstring subPath = subEntry.path().wstring();
                            if (IsSafeToScanOrDelete(subPath) && addedPaths.find(ToLower(subPath)) == addedPaths.end()) {
                                LeftoverItem item;
                                item.type = LeftoverType::Folder;
                                item.displayType = L"Program Subfolder";
                                item.fullPath = subPath;
                                item.sizeBytes = CalculateFolderSize(subPath);
                                item.selected = true;
                                results.push_back(item);
                                addedPaths.insert(ToLower(subPath));
                            }
                        } else if (isSharedVendor) {
                            // Inspect Level 3 inside shared vendor roots (e.g. Vendor\Suite\App)
                            std::error_code l3Ec;
                            for (fs::directory_iterator l3It(subEntry.path(), fs::directory_options::skip_permission_denied, l3Ec), l3End;
                                 !l3Ec && l3It != l3End; l3It.increment(l3Ec)) {
                                if (cancelToken && cancelToken->load()) return;
                                std::error_code l3EntryEc;
                                if (!l3It->is_directory(l3EntryEc)) continue;
                                std::wstring l3Name = l3It->path().filename().wstring();
                                if (ContainsSiblingExclusion(l3Name, siblingExclusions)) continue;
                                if (MatchFolderName(l3Name, keywords)) {
                                    std::wstring l3Path = l3It->path().wstring();
                                    if (IsSafeToScanOrDelete(l3Path) && addedPaths.find(ToLower(l3Path)) == addedPaths.end()) {
                                        LeftoverItem item;
                                        item.type = LeftoverType::Folder;
                                        item.displayType = L"Program Subfolder";
                                        item.fullPath = l3Path;
                                        item.sizeBytes = CalculateFolderSize(l3Path);
                                        item.selected = true;
                                        results.push_back(item);
                                        addedPaths.insert(ToLower(l3Path));
                                    }
                                }
                            }
                        }
                    }
                }
            }
        } catch (...) {}
    }

    // 3. Scan Start Menu and Startup folders for orphaned shortcuts (.lnk)
    std::vector<std::pair<REFKNOWNFOLDERID, std::wstring>> shortcutRoots = {
        { FOLDERID_Programs,       L"Start Menu Shortcut" },
        { FOLDERID_CommonPrograms, L"Start Menu Shortcut" },
        { FOLDERID_Startup,        L"Startup Shortcut" },
        { FOLDERID_CommonStartup,  L"Startup Shortcut" }
    };
    for (const auto& sc : shortcutRoots) {
        if (cancelToken && cancelToken->load()) return;
        PWSTR scPathPtr = nullptr;
        if (FAILED(SHGetKnownFolderPath(sc.first, 0, nullptr, &scPathPtr))) continue;
        std::wstring scRoot = scPathPtr;
        CoTaskMemFree(scPathPtr);

        std::error_code ec;
        if (!fs::exists(scRoot, ec) || !fs::is_directory(scRoot, ec)) continue;
        try {
            for (fs::recursive_directory_iterator it(scRoot, fs::directory_options::skip_permission_denied, ec), end;
                 !ec && it != end; it.increment(ec)) {
                if (cancelToken && cancelToken->load()) return;
                if (it.depth() > 2) { it.disable_recursion_pending(); continue; }
                std::error_code entryEc;
                if (!it->is_regular_file(entryEc)) continue;
                std::wstring ext = ToLower(it->path().extension().wstring());
                if (ext != L".lnk") continue;
                std::wstring stem = it->path().stem().wstring();
                if (ContainsSiblingExclusion(stem, siblingExclusions)) continue;
                if (MatchFolderName(stem, keywords)) {
                    std::wstring fullPath = it->path().wstring();
                    if (IsSafeToScanOrDelete(fullPath) && addedPaths.find(ToLower(fullPath)) == addedPaths.end()) {
                        LeftoverItem item;
                        item.type = LeftoverType::File;
                        item.displayType = sc.second;
                        item.fullPath = fullPath;
                        uint64_t fsz = it->file_size(entryEc);
                        item.sizeBytes = entryEc ? 0 : fsz;
                        item.selected = true;
                        results.push_back(item);
                        addedPaths.insert(ToLower(fullPath));
                    }
                }
            }
        } catch (...) {}
    }
}

void Cleaner::ScanRegistry(const std::vector<std::wstring>& keywords,
                           const std::vector<std::wstring>& siblingExclusions,
                           const InstalledApp& app,
                           std::vector<LeftoverItem>& results,
                           ScanProgressCallback onProgress,
                           const std::atomic<bool>* cancelToken) {
    struct RegNode {
        HKEY root;
        std::wstring rootName;
        std::wstring subPath;
        REGSAM samDesired;
    };

    // Notice: For WOW64 32-bit registry, open "Software" with KEY_WOW64_32KEY (Windows automatically redirects to WOW6432Node)
    std::vector<RegNode> nodes = {
        { HKEY_CURRENT_USER, L"HKCU", L"Software", 0 },
        { HKEY_LOCAL_MACHINE, L"HKLM", L"Software", KEY_WOW64_64KEY },
        { HKEY_LOCAL_MACHINE, L"HKLM", L"Software", KEY_WOW64_32KEY }
    };

    std::set<std::wstring> addedKeys;
    int nodeIdx = 0;

    for (const auto& node : nodes) {
        if (cancelToken && cancelToken->load()) return;

        nodeIdx++;
        int pct = 50 + (nodeIdx * 45 / 3);

        HKEY hKey = nullptr;
        if (RegOpenKeyExW(node.root, node.subPath.c_str(), 0, KEY_READ | node.samDesired, &hKey) != ERROR_SUCCESS) {
            continue;
        }

        DWORD index = 0;
        wchar_t keyName[256];
        DWORD keyLen = sizeof(keyName) / sizeof(keyName[0]);

        while (RegEnumKeyExW(hKey, index++, keyName, &keyLen, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
            if (cancelToken && cancelToken->load()) {
                RegCloseKey(hKey);
                return;
            }

            std::wstring subKeyStr = keyName;
            std::wstring lowerSubKey = ToLower(subKeyStr);

            if (onProgress) {
                onProgress(L"Scanning Windows Registry...", node.rootName + L"\\" + node.subPath + L"\\" + subKeyStr, pct);
            }

            // Sibling App Protection in Registry
            if (ContainsSiblingExclusion(subKeyStr, siblingExclusions)) {
                keyLen = sizeof(keyName) / sizeof(keyName[0]);
                continue;
            }

            if (IsSafeToScanOrDelete(lowerSubKey)) {
                // Check if this subkey is a shared vendor root
                bool isSharedVendor = false;
                for (const auto& vendor : G_SHARED_VENDOR_ROOTS) {
                    if (lowerSubKey == vendor) {
                        isSharedVendor = true;
                        break;
                    }
                }

                if (!isSharedVendor && MatchFolderName(subKeyStr, keywords)) {
                    std::wstring relativePath = node.subPath + L"\\" + subKeyStr;
                    std::wstring fullDisplayPath = node.rootName + L"\\" + relativePath;

                    if (addedKeys.find(ToLower(fullDisplayPath)) == addedKeys.end()) {
                        LeftoverItem item;
                        item.type = LeftoverType::RegistryKey;
                        item.displayType = L"Registry Key";
                        item.fullPath = fullDisplayPath;
                        item.regRoot = node.root;
                        item.regSubKey = relativePath;
                        item.regSam = node.samDesired;
                        item.selected = true;
                        results.push_back(item);
                        addedKeys.insert(ToLower(fullDisplayPath));
                    }
                } else {
                    // Check subkeys under vendor key (e.g. Software\Vendor\App)
                    HKEY hSubKey = nullptr;
                    if (RegOpenKeyExW(hKey, subKeyStr.c_str(), 0, KEY_READ | node.samDesired, &hSubKey) == ERROR_SUCCESS) {
                        DWORD subIndex = 0;
                        wchar_t childKeyName[256];
                        DWORD childKeyLen = sizeof(childKeyName) / sizeof(childKeyName[0]);

                        while (RegEnumKeyExW(hSubKey, subIndex++, childKeyName, &childKeyLen, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
                            if (cancelToken && cancelToken->load()) {
                                RegCloseKey(hSubKey);
                                RegCloseKey(hKey);
                                return;
                            }

                            std::wstring childStr = childKeyName;

                            // Sibling App Protection for subkeys
                            if (ContainsSiblingExclusion(childStr, siblingExclusions)) {
                                childKeyLen = sizeof(childKeyName) / sizeof(childKeyName[0]);
                                continue;
                            }

                            if (MatchFolderName(childStr, keywords)) {
                                std::wstring childRelative = node.subPath + L"\\" + subKeyStr + L"\\" + childStr;
                                std::wstring childDisplay = node.rootName + L"\\" + childRelative;

                                if (addedKeys.find(ToLower(childDisplay)) == addedKeys.end()) {
                                    LeftoverItem item;
                                    item.type = LeftoverType::RegistryKey;
                                    item.displayType = L"Registry Subkey";
                                    item.fullPath = childDisplay;
                                    item.regRoot = node.root;
                                    item.regSubKey = childRelative;
                                    item.regSam = node.samDesired;
                                    item.selected = true;
                                    results.push_back(item);
                                    addedKeys.insert(ToLower(childDisplay));
                                }
                            } else if (isSharedVendor) {
                                // Check Level 3 under shared vendor registry keys (e.g. Software\Vendor\Suite\App)
                                HKEY hL3Parent = nullptr;
                                if (RegOpenKeyExW(hSubKey, childStr.c_str(), 0, KEY_READ | node.samDesired, &hL3Parent) == ERROR_SUCCESS) {
                                    DWORD l3Index = 0;
                                    wchar_t l3Name[256];
                                    DWORD l3Len = sizeof(l3Name) / sizeof(l3Name[0]);
                                    while (RegEnumKeyExW(hL3Parent, l3Index++, l3Name, &l3Len, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
                                        if (cancelToken && cancelToken->load()) {
                                            RegCloseKey(hL3Parent);
                                            RegCloseKey(hSubKey);
                                            RegCloseKey(hKey);
                                            return;
                                        }
                                        std::wstring l3Str = l3Name;
                                        if (!ContainsSiblingExclusion(l3Str, siblingExclusions) && MatchFolderName(l3Str, keywords)) {
                                            std::wstring l3Rel = node.subPath + L"\\" + subKeyStr + L"\\" + childStr + L"\\" + l3Str;
                                            std::wstring l3Disp = node.rootName + L"\\" + l3Rel;
                                            if (addedKeys.find(ToLower(l3Disp)) == addedKeys.end()) {
                                                LeftoverItem item;
                                                item.type = LeftoverType::RegistryKey;
                                                item.displayType = L"Registry Subkey";
                                                item.fullPath = l3Disp;
                                                item.regRoot = node.root;
                                                item.regSubKey = l3Rel;
                                                item.regSam = node.samDesired;
                                                item.selected = true;
                                                results.push_back(item);
                                                addedKeys.insert(ToLower(l3Disp));
                                            }
                                        }
                                        l3Len = sizeof(l3Name) / sizeof(l3Name[0]);
                                    }
                                    RegCloseKey(hL3Parent);
                                }
                            }
                            childKeyLen = sizeof(childKeyName) / sizeof(childKeyName[0]);
                        }
                        RegCloseKey(hSubKey);
                    }
                }
            }
            keyLen = sizeof(keyName) / sizeof(keyName[0]);
        }
        RegCloseKey(hKey);
    }

    // Check the uninstall registry entry itself
    if (app.rootKey != nullptr && !app.fullRegistryPath.empty()) {
        std::wstring rootName = (app.rootKey == HKEY_LOCAL_MACHINE) ? L"HKLM" : L"HKCU";
        std::wstring fullDisplay = rootName + L"\\" + app.fullRegistryPath;

        HKEY hCheck = nullptr;
        REGSAM samDesired = KEY_READ;
        if (app.is64Bit) samDesired |= KEY_WOW64_64KEY;
        else samDesired |= KEY_WOW64_32KEY;

        if (RegOpenKeyExW(app.rootKey, app.fullRegistryPath.c_str(), 0, samDesired, &hCheck) == ERROR_SUCCESS) {
            RegCloseKey(hCheck);
            if (addedKeys.find(ToLower(fullDisplay)) == addedKeys.end()) {
                LeftoverItem item;
                item.type = LeftoverType::RegistryKey;
                item.displayType = L"Uninstall Registry Key";
                item.fullPath = fullDisplay;
                item.regRoot = app.rootKey;
                item.regSubKey = app.fullRegistryPath;
                item.regSam = samDesired;
                item.selected = true;
                results.push_back(item);
                addedKeys.insert(ToLower(fullDisplay));
            }
        }
    }

    // Check autostart Run registry values referencing the app's installLocation
    std::wstring lowerInstallLoc = ToLower(app.installLocation);
    while (!lowerInstallLoc.empty() && (lowerInstallLoc.back() == L'\\' || lowerInstallLoc.back() == L'/')) {
        lowerInstallLoc.pop_back();
    }
    if (lowerInstallLoc.size() >= 6) {
        std::vector<RegNode> runNodes = {
            { HKEY_CURRENT_USER,  L"HKCU", L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0 },
            { HKEY_LOCAL_MACHINE, L"HKLM", L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", KEY_WOW64_64KEY },
            { HKEY_LOCAL_MACHINE, L"HKLM", L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", KEY_WOW64_32KEY }
        };
        for (const auto& rn : runNodes) {
            if (cancelToken && cancelToken->load()) return;
            HKEY hRun = nullptr;
            if (RegOpenKeyExW(rn.root, rn.subPath.c_str(), 0, KEY_READ | rn.samDesired, &hRun) != ERROR_SUCCESS) {
                continue;
            }
            DWORD valIdx = 0;
            wchar_t valName[512];
            DWORD valNameLen = sizeof(valName) / sizeof(valName[0]);
            DWORD valType = 0;
            wchar_t valData[2048];
            DWORD valDataBytes = sizeof(valData);
            while (RegEnumValueW(hRun, valIdx++, valName, &valNameLen, nullptr, &valType,
                                 reinterpret_cast<LPBYTE>(valData), &valDataBytes) == ERROR_SUCCESS) {
                if ((valType == REG_SZ || valType == REG_EXPAND_SZ) && valDataBytes >= sizeof(wchar_t)) {
                    valData[std::min<size_t>(valDataBytes / sizeof(wchar_t), 2047)] = L'\0';
                    std::wstring lowerData = ToLower(valData);
                    if (lowerData.find(lowerInstallLoc) != std::wstring::npos) {
                        std::wstring disp = rn.rootName + L"\\" + rn.subPath + L"\\" + valName;
                        if (addedKeys.find(ToLower(disp)) == addedKeys.end()) {
                            LeftoverItem item;
                            item.type = LeftoverType::RegistryValue;
                            item.displayType = L"Startup Registry Value";
                            item.fullPath = disp;
                            item.regRoot = rn.root;
                            item.regSubKey = rn.subPath;
                            item.regSam = rn.samDesired;
                            item.regValueName = valName;
                            item.selected = true;
                            results.push_back(item);
                            addedKeys.insert(ToLower(disp));
                        }
                    }
                }
                valNameLen = sizeof(valName) / sizeof(valName[0]);
                valDataBytes = sizeof(valData);
            }
            RegCloseKey(hRun);
        }
    }
}

std::vector<LeftoverItem> Cleaner::ScanLeftovers(const InstalledApp& app,
                                                const std::vector<InstalledApp>& allInstalledApps,
                                                ScanProgressCallback onProgress,
                                                const std::atomic<bool>* cancelToken) {
    std::vector<LeftoverItem> results;

    // Dedicated Leftover Scan for Windows Store (UWP / MSIX) Apps
    if (app.isWindowsStoreApp) {
        if (onProgress) {
            onProgress(L"Scanning Store App Traces...", app.displayName, 20);
        }

        // 1. Package install root in WindowsApps
        if (!app.installLocation.empty()) {
            std::error_code ec;
            if (fs::exists(app.installLocation, ec)) {
                LeftoverItem item;
                item.type = LeftoverType::Folder;
                item.displayType = L"WindowsApps Package";
                item.fullPath = app.installLocation;
                item.sizeBytes = CalculateFolderSize(app.installLocation);
                item.selected = true;
                results.push_back(item);
            }
        }

        if (cancelToken && cancelToken->load()) return results;
        if (onProgress) {
            onProgress(L"Scanning Store App Local Data...", app.displayName, 50);
        }

        // 2. LocalAppData Packages folder (settings, cache, local state)
        if (!app.packageFamilyName.empty()) {
            PWSTR localAppData = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData))) {
                std::wstring pkgDataPath = std::wstring(localAppData) + L"\\Packages\\" + app.packageFamilyName;
                CoTaskMemFree(localAppData);
                std::error_code ec;
                if (fs::exists(pkgDataPath, ec)) {
                    LeftoverItem item;
                    item.type = LeftoverType::Folder;
                    item.displayType = L"Application Data & Cache";
                    item.fullPath = pkgDataPath;
                    item.sizeBytes = CalculateFolderSize(pkgDataPath);
                    item.selected = true;
                    results.push_back(item);
                }
            }
        }

        if (cancelToken && cancelToken->load()) return results;
        if (onProgress) {
            onProgress(L"Scanning Store App Registry...", app.displayName, 80);
        }

        // 3. Registry Package Registration
        if (!app.packageFullName.empty()) {
            std::wstring regPkg = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages\\" + app.packageFullName;
            HKEY hCheck = nullptr;
            if (RegOpenKeyExW(HKEY_CURRENT_USER, regPkg.c_str(), 0, KEY_READ, &hCheck) == ERROR_SUCCESS) {
                RegCloseKey(hCheck);
                LeftoverItem item;
                item.type = LeftoverType::RegistryKey;
                item.displayType = L"AppModel Registry Key";
                item.fullPath = L"HKCU\\" + regPkg;
                item.regRoot = HKEY_CURRENT_USER;
                item.regSubKey = regPkg;
                item.selected = true;
                results.push_back(item);
            }
        }

        // 4. Registry SystemAppData
        if (!app.packageFamilyName.empty()) {
            std::wstring regSys = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\SystemAppData\\" + app.packageFamilyName;
            HKEY hCheck = nullptr;
            if (RegOpenKeyExW(HKEY_CURRENT_USER, regSys.c_str(), 0, KEY_READ, &hCheck) == ERROR_SUCCESS) {
                RegCloseKey(hCheck);
                LeftoverItem item;
                item.type = LeftoverType::RegistryKey;
                item.displayType = L"SystemAppData Registry Key";
                item.fullPath = L"HKCU\\" + regSys;
                item.regRoot = HKEY_CURRENT_USER;
                item.regSubKey = regSys;
                item.selected = true;
                results.push_back(item);
            }
        }

        if (onProgress) {
            onProgress(L"Finalizing Scan...", L"Complete", 100);
        }

        return results;
    }

    std::vector<std::wstring> keywords = GenerateSearchKeywords(app);
    std::vector<std::wstring> siblingExclusions = GenerateSiblingExclusions(app, allInstalledApps);

    if (keywords.empty()) {
        return results;
    }

    if (onProgress) {
        onProgress(L"Initializing Deep Scan...", app.displayName, 5);
    }

    if (cancelToken && cancelToken->load()) return results;

    // 1. Scan filesystem (5% to 50%)
    ScanFileSystem(keywords, siblingExclusions, app.installLocation, results, onProgress, cancelToken);

    if (cancelToken && cancelToken->load()) return results;

    // 2. Scan registry (50% to 95%)
    ScanRegistry(keywords, siblingExclusions, app, results, onProgress, cancelToken);

    if (cancelToken && cancelToken->load()) return results;

    if (onProgress) {
        onProgress(L"Finalizing Scan...", L"Analyzing trace results", 100);
    }

    return results;
}

namespace {
    bool SafeDeleteToRecycleBin(const std::wstring& path) {
        // Double-null terminated string required for SHFileOperationW
        std::vector<wchar_t> fromBuf(path.length() + 2, 0);
        wcsncpy_s(fromBuf.data(), fromBuf.size(), path.c_str(), path.length());

        SHFILEOPSTRUCTW fileOp = { 0 };
        fileOp.wFunc = FO_DELETE;
        fileOp.pFrom = fromBuf.data();
        fileOp.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;

        int res = SHFileOperationW(&fileOp);
        return (res == 0 && !fileOp.fAnyOperationsAborted);
    }

    // Minimal Restart Manager ABI definitions so we can load rstrtmgr.dll dynamically
    // without requiring extra import library changes across MSVC and MinGW toolchains.
    struct RmUniqueProcess {
        DWORD dwProcessId;
        FILETIME ProcessStartTime;
    };

    struct RmProcessInfo {
        RmUniqueProcess Process;
        WCHAR strAppName[256];
        WCHAR strServiceShortName[64];
        UINT ApplicationType;
        ULONG AppStatus;
        DWORD TSSessionId;
        BOOL bRestartable;
    };

    using FnRmStartSession = DWORD(WINAPI*)(DWORD*, DWORD, WCHAR[]);
    using FnRmRegisterResources = DWORD(WINAPI*)(DWORD, UINT, LPCWSTR[], UINT, RmUniqueProcess[], UINT, LPCWSTR[]);
    using FnRmGetList = DWORD(WINAPI*)(DWORD, UINT*, UINT*, RmProcessInfo[], LPDWORD);
    using FnRmEndSession = DWORD(WINAPI*)(DWORD);

    void EnableDebugPrivilegeOnce() {
        static bool attempted = false;
        if (attempted) return;
        attempted = true;

        HANDLE hToken = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken)) {
            return;
        }

        LUID luid = { 0 };
        if (LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid)) {
            TOKEN_PRIVILEGES tp = { 0 };
            tp.PrivilegeCount = 1;
            tp.Privileges[0].Luid = luid;
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            AdjustTokenPrivileges(hToken, FALSE, &tp, sizeof(tp), nullptr, nullptr);
        }
        CloseHandle(hToken);
    }

    std::wstring NormalizePathForCompare(const std::wstring& rawPath) {
        std::wstring p = ToLower(rawPath);
        std::replace(p.begin(), p.end(), L'/', L'\\');
        if (p.rfind(L"\\\\?\\", 0) == 0) {
            p = p.substr(4);
        }
        while (p.size() > 3 && p.back() == L'\\') {
            p.pop_back();
        }
        return p;
    }

    bool IsPathEqualOrUnder(const std::wstring& candidatePath, const std::wstring& rootPath) {
        std::wstring cand = NormalizePathForCompare(candidatePath);
        std::wstring root = NormalizePathForCompare(rootPath);
        if (cand.empty() || root.empty()) return false;
        if (cand == root) return true;
        return (cand.size() > root.size() &&
                cand.compare(0, root.size(), root) == 0 &&
                cand[root.size()] == L'\\');
    }

    bool IsSafePathForProcessUnlock(const std::wstring& path) {
        if (!Cleaner::IsSafeToScanOrDelete(path)) return false;

        std::wstring norm = NormalizePathForCompare(path);
        if (norm.length() <= 3) return false;

        // Never kill processes/services for anything inside the Windows directory
        wchar_t winDir[MAX_PATH] = { 0 };
        if (GetWindowsDirectoryW(winDir, MAX_PATH) > 0) {
            if (IsPathEqualOrUnder(norm, winDir)) {
                return false;
            }
        }
        return true;
    }

    std::wstring ExtractExePathFromCommandLine(const std::wstring& rawCmd) {
        std::wstring cmd = rawCmd;
        Trim(cmd);
        if (cmd.empty()) return L"";

        if (cmd.rfind(L"\\??\\", 0) == 0) {
            cmd = cmd.substr(4);
        }

        if (cmd.front() == L'"') {
            size_t closeQuote = cmd.find(L'"', 1);
            if (closeQuote != std::wstring::npos) {
                return cmd.substr(1, closeQuote - 1);
            }
            return cmd.substr(1);
        }

        std::wstring lower = ToLower(cmd);
        for (const wchar_t* ext : { L".exe", L".sys" }) {
            size_t pos = lower.find(ext);
            while (pos != std::wstring::npos) {
                size_t endPos = pos + wcslen(ext);
                if (endPos == cmd.size() || iswspace(cmd[endPos])) {
                    return cmd.substr(0, endPos);
                }
                pos = lower.find(ext, endPos);
            }
        }

        size_t firstSpace = cmd.find_first_of(L" \t");
        if (firstSpace != std::wstring::npos) {
            return cmd.substr(0, firstSpace);
        }
        return cmd;
    }

    std::wstring GetFileNameLower(const std::wstring& path) {
        size_t pos = path.find_last_of(L"\\/");
        std::wstring name = (pos != std::wstring::npos) ? path.substr(pos + 1) : path;
        return ToLower(name);
    }

    bool IsProtectedProcess(DWORD pid, const std::wstring& exeNameOrPath, const std::wstring& fullPath) {
        if (pid <= 4 || pid == GetCurrentProcessId()) {
            return true;
        }

        static const std::unordered_set<std::wstring> kProtectedExes = {
            L"system", L"registry", L"smss.exe", L"csrss.exe", L"wininit.exe",
            L"services.exe", L"lsass.exe", L"lsaiso.exe", L"svchost.exe",
            L"winlogon.exe", L"dwm.exe", L"explorer.exe", L"taskmgr.exe",
            L"audiodg.exe", L"fontdrvhost.exe", L"sihost.exe", L"ctfmon.exe",
            L"conhost.exe", L"spoolsv.exe", L"msmpeng.exe", L"nissrv.exe",
            L"securityhealthservice.exe", L"searchindexer.exe", L"zero.exe"
        };

        std::wstring exeLower = GetFileNameLower(exeNameOrPath);
        if (kProtectedExes.find(exeLower) != kProtectedExes.end()) {
            return true;
        }

        if (!fullPath.empty()) {
            std::wstring fullLower = NormalizePathForCompare(fullPath);
            std::wstring fullExeLower = GetFileNameLower(fullLower);
            if (kProtectedExes.find(fullExeLower) != kProtectedExes.end()) {
                return true;
            }
            if (fullLower.find(L"\\windows\\system32\\") != std::wstring::npos ||
                fullLower.find(L"\\windows\\syswow64\\") != std::wstring::npos ||
                fullLower.find(L"\\windows\\winsxs\\") != std::wstring::npos) {
                return true;
            }
        }
        return false;
    }

    bool IsProtectedService(const std::wstring& serviceName) {
        std::wstring lower = ToLower(serviceName);
        static const std::unordered_set<std::wstring> kProtectedServices = {
            L"rpcss", L"dcomlaunch", L"plugplay", L"winmgmt", L"eventlog",
            L"schedule", L"trustedinstaller", L"wuauserv", L"mpssvc", L"bfe",
            L"lanmanserver", L"lanmanworkstation", L"dhcp", L"dnscache",
            L"themes", L"wsearch", L"bits", L"cryptsvc", L"samss", L"profsvc",
            L"audiosrv", L"audioendpointbuilder", L"brokerinfrastructure",
            L"systemeventsbroker", L"timebrokersvc", L"camsvc", L"appidsvc",
            L"seclogon", L"sens", L"shellhwdetection", L"storageservice",
            L"sysmain", L"wersvc", L"windefend", L"securityhealthservice", L"wscsvc"
        };
        return kProtectedServices.find(lower) != kProtectedServices.end();
    }

    std::wstring QueryProcessImagePathByPid(DWORD pid) {
        std::wstring result;
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (hProc) {
            wchar_t buf[MAX_PATH * 2] = { 0 };
            DWORD len = static_cast<DWORD>(std::size(buf));
            if (QueryFullProcessImageNameW(hProc, 0, buf, &len) && len > 0) {
                result.assign(buf, len);
            }
            CloseHandle(hProc);
        }
        return result;
    }

    bool IsFileLikelyLocked(const std::wstring& filePath) {
        HANDLE hFile = CreateFileW(
            filePath.c_str(),
            DELETE,
            0,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
            nullptr
        );
        if (hFile != INVALID_HANDLE_VALUE) {
            CloseHandle(hFile);
            return false;
        }
        DWORD err = GetLastError();
        return (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION || err == ERROR_ACCESS_DENIED);
    }

    std::vector<std::wstring> CollectLockedCandidateFiles(const std::wstring& targetPath, bool isFolder) {
        std::vector<std::wstring> lockedFiles;
        if (!isFolder) {
            lockedFiles.push_back(targetPath);
            return lockedFiles;
        }

        std::vector<std::wstring> fallbackExecutables;
        std::error_code ec;
        size_t inspected = 0;
        constexpr size_t kMaxInspect = 2000;
        constexpr size_t kMaxRegister = 64;

        for (fs::recursive_directory_iterator it(targetPath, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (++inspected > kMaxInspect) break;

            std::error_code entryEc;
            if (!it->is_regular_file(entryEc)) continue;

            std::wstring filePath = it->path().wstring();
            if (IsFileLikelyLocked(filePath)) {
                lockedFiles.push_back(filePath);
                if (lockedFiles.size() >= kMaxRegister) break;
            } else if (fallbackExecutables.size() < kMaxRegister) {
                std::wstring ext = ToLower(it->path().extension().wstring());
                if (ext == L".exe" || ext == L".dll" || ext == L".ocx" || ext == L".sys") {
                    fallbackExecutables.push_back(filePath);
                }
            }
        }

        if (lockedFiles.empty()) {
            return fallbackExecutables;
        }
        return lockedFiles;
    }

    void QueryRestartManagerLocks(const std::vector<std::wstring>& files,
                                  std::set<DWORD>& outPids,
                                  std::set<std::wstring>& outServices) {
        if (files.empty()) return;

        HMODULE hRm = LoadLibraryW(L"rstrtmgr.dll");
        if (!hRm) return;

        auto pRmStartSession = reinterpret_cast<FnRmStartSession>(GetProcAddress(hRm, "RmStartSession"));
        auto pRmRegisterResources = reinterpret_cast<FnRmRegisterResources>(GetProcAddress(hRm, "RmRegisterResources"));
        auto pRmGetList = reinterpret_cast<FnRmGetList>(GetProcAddress(hRm, "RmGetList"));
        auto pRmEndSession = reinterpret_cast<FnRmEndSession>(GetProcAddress(hRm, "RmEndSession"));

        if (!pRmStartSession || !pRmRegisterResources || !pRmGetList || !pRmEndSession) {
            FreeLibrary(hRm);
            return;
        }

        DWORD dwSession = 0;
        WCHAR szSessionKey[64] = { 0 };
        if (pRmStartSession(&dwSession, 0, szSessionKey) != ERROR_SUCCESS) {
            FreeLibrary(hRm);
            return;
        }

        std::vector<LPCWSTR> filePtrs;
        filePtrs.reserve(files.size());
        for (const auto& f : files) {
            filePtrs.push_back(f.c_str());
        }

        if (pRmRegisterResources(dwSession, static_cast<UINT>(filePtrs.size()), filePtrs.data(),
                                 0, nullptr, 0, nullptr) == ERROR_SUCCESS) {
            UINT nProcInfoNeeded = 0;
            UINT nProcInfo = 0;
            DWORD dwReason = 0;
            DWORD res = pRmGetList(dwSession, &nProcInfoNeeded, &nProcInfo, nullptr, &dwReason);
            if (res == ERROR_MORE_DATA && nProcInfoNeeded > 0) {
                std::vector<RmProcessInfo> procInfos(nProcInfoNeeded + 4);
                nProcInfo = static_cast<UINT>(procInfos.size());
                res = pRmGetList(dwSession, &nProcInfoNeeded, &nProcInfo, procInfos.data(), &dwReason);
                if (res == ERROR_SUCCESS) {
                    for (UINT i = 0; i < nProcInfo; ++i) {
                        const auto& info = procInfos[i];
                        // ApplicationType == 3 corresponds to RmService
                        if (info.ApplicationType == 3 && info.strServiceShortName[0] != L'\0') {
                            outServices.insert(info.strServiceShortName);
                        } else if (info.Process.dwProcessId != 0) {
                            outPids.insert(info.Process.dwProcessId);
                        }
                    }
                }
            }
        }

        pRmEndSession(dwSession);
        FreeLibrary(hRm);
    }

    bool StopSingleServiceAndWait(SC_HANDLE hScm, const std::wstring& serviceName, std::set<std::wstring>& visited) {
        std::wstring lowerName = ToLower(serviceName);
        if (visited.find(lowerName) != visited.end() || IsProtectedService(lowerName)) {
            return false;
        }
        visited.insert(lowerName);

        SC_HANDLE hSvc = OpenServiceW(hScm, serviceName.c_str(),
                                      SERVICE_STOP | SERVICE_QUERY_STATUS | SERVICE_ENUMERATE_DEPENDENTS);
        if (!hSvc) {
            return false;
        }

        SERVICE_STATUS_PROCESS ssp = { 0 };
        DWORD bytesNeeded = 0;
        if (QueryServiceStatusEx(hSvc, SC_STATUS_PROCESS_INFO,
                                 reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytesNeeded)) {
            if (ssp.dwCurrentState == SERVICE_STOPPED) {
                CloseServiceHandle(hSvc);
                return true;
            }
        }

        // Stop any active dependent services first
        DWORD depBytesNeeded = 0;
        DWORD depCount = 0;
        if (!EnumDependentServicesW(hSvc, SERVICE_ACTIVE, nullptr, 0, &depBytesNeeded, &depCount) &&
            GetLastError() == ERROR_MORE_DATA && depBytesNeeded > 0) {
            std::vector<BYTE> depBuf(depBytesNeeded);
            auto* deps = reinterpret_cast<LPENUM_SERVICE_STATUSW>(depBuf.data());
            if (EnumDependentServicesW(hSvc, SERVICE_ACTIVE, deps, depBytesNeeded, &depBytesNeeded, &depCount)) {
                for (DWORD i = 0; i < depCount; ++i) {
                    if (deps[i].lpServiceName) {
                        StopSingleServiceAndWait(hScm, deps[i].lpServiceName, visited);
                    }
                }
            }
        }

        SERVICE_STATUS status = { 0 };
        bool stopSent = (ControlService(hSvc, SERVICE_CONTROL_STOP, &status) != FALSE) ||
                        (GetLastError() == ERROR_SERVICE_NOT_ACTIVE);

        if (stopSent) {
            ULONGLONG startTick = GetTickCount64();
            while (QueryServiceStatusEx(hSvc, SC_STATUS_PROCESS_INFO,
                                        reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytesNeeded)) {
                if (ssp.dwCurrentState == SERVICE_STOPPED) {
                    CloseServiceHandle(hSvc);
                    return true;
                }
                if (GetTickCount64() - startTick > 6000) {
                    break;
                }
                Sleep(150);
            }
        }

        CloseServiceHandle(hSvc);
        return false;
    }

    struct EnumCloseCtx {
        const std::set<DWORD>* pids;
    };

    BOOL CALLBACK EnumWindowsCloseProc(HWND hwnd, LPARAM lParam) {
        auto* ctx = reinterpret_cast<EnumCloseCtx*>(lParam);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid != 0 && ctx->pids->find(pid) != ctx->pids->end()) {
            DWORD_PTR res = 0;
            SendMessageTimeoutW(hwnd, WM_CLOSE, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 250, &res);
        }
        return TRUE;
    }

    bool TerminateLockingProcesses(const std::set<DWORD>& candidatePids) {
        std::set<DWORD> targetPids;
        for (DWORD pid : candidatePids) {
            std::wstring fullPath = QueryProcessImagePathByPid(pid);
            if (!IsProtectedProcess(pid, fullPath, fullPath)) {
                targetPids.insert(pid);
            }
        }

        if (targetPids.empty()) return false;

        // 1. Try graceful close first for processes owning windows
        EnumCloseCtx ctx{ &targetPids };
        EnumWindows(EnumWindowsCloseProc, reinterpret_cast<LPARAM>(&ctx));

        std::vector<HANDLE> waitHandles;
        for (DWORD pid : targetPids) {
            HANDLE hProc = OpenProcess(SYNCHRONIZE, FALSE, pid);
            if (hProc) waitHandles.push_back(hProc);
        }
        if (!waitHandles.empty()) {
            DWORD count = static_cast<DWORD>(std::min<size_t>(waitHandles.size(), MAXIMUM_WAIT_OBJECTS));
            WaitForMultipleObjects(count, waitHandles.data(), TRUE, 700);
            for (HANDLE h : waitHandles) CloseHandle(h);
        }

        // 2. Force-terminate any target processes still running
        bool terminatedAny = false;
        for (DWORD pid : targetPids) {
            HANDLE hProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
            if (!hProc) continue;

            if (WaitForSingleObject(hProc, 0) == WAIT_TIMEOUT) {
                if (TerminateProcess(hProc, 1)) {
                    WaitForSingleObject(hProc, 2000);
                    terminatedAny = true;
                }
            } else {
                terminatedAny = true;
            }
            CloseHandle(hProc);
        }

        return terminatedAny;
    }

    bool UnlockPathForDeletion(const std::wstring& targetPath,
                               bool isFolder,
                               std::set<std::wstring>& outOwnedServices) {
        if (!IsSafePathForProcessUnlock(targetPath)) {
            return false;
        }

        EnableDebugPrivilegeOnce();

        std::set<DWORD> lockingPids;
        std::set<std::wstring> lockingServices;

        // 1. Find running processes whose executable lives inside targetPath
        HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (hSnap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe = { sizeof(pe) };
            if (Process32FirstW(hSnap, &pe)) {
                do {
                    std::wstring fullPath = QueryProcessImagePathByPid(pe.th32ProcessID);
                    if (!fullPath.empty() && IsPathEqualOrUnder(fullPath, targetPath)) {
                        if (!IsProtectedProcess(pe.th32ProcessID, pe.szExeFile, fullPath)) {
                            lockingPids.insert(pe.th32ProcessID);
                        }
                    }
                } while (Process32NextW(hSnap, &pe));
            }
            CloseHandle(hSnap);
        }

        // 2. Find active Windows Services whose binary path is inside targetPath (or shares a locking PID)
        SC_HANDLE hScm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE);
        if (hScm) {
            DWORD bytesNeeded = 0;
            DWORD serviceCount = 0;
            DWORD resumeHandle = 0;
            EnumServicesStatusExW(hScm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE,
                                  nullptr, 0, &bytesNeeded, &serviceCount, &resumeHandle, nullptr);
            if (GetLastError() == ERROR_MORE_DATA && bytesNeeded > 0) {
                std::vector<BYTE> buf(bytesNeeded);
                resumeHandle = 0;
                if (EnumServicesStatusExW(hScm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE,
                                          buf.data(), bytesNeeded, &bytesNeeded, &serviceCount, &resumeHandle, nullptr)) {
                    auto* svcs = reinterpret_cast<LPENUM_SERVICE_STATUS_PROCESSW>(buf.data());
                    for (DWORD i = 0; i < serviceCount; ++i) {
                        if (!svcs[i].lpServiceName) continue;
                        std::wstring svcName = svcs[i].lpServiceName;
                        if (IsProtectedService(svcName)) continue;

                        bool matchesTarget = (svcs[i].ServiceStatusProcess.dwProcessId != 0 &&
                                              lockingPids.find(svcs[i].ServiceStatusProcess.dwProcessId) != lockingPids.end());

                        SC_HANDLE hSvc = OpenServiceW(hScm, svcName.c_str(), SERVICE_QUERY_CONFIG);
                        if (hSvc) {
                            DWORD cfgNeeded = 0;
                            QueryServiceConfigW(hSvc, nullptr, 0, &cfgNeeded);
                            if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && cfgNeeded > 0) {
                                std::vector<BYTE> cfgBuf(cfgNeeded);
                                auto* pCfg = reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(cfgBuf.data());
                                if (QueryServiceConfigW(hSvc, pCfg, cfgNeeded, &cfgNeeded) && pCfg->lpBinaryPathName) {
                                    std::wstring exePath = ExtractExePathFromCommandLine(pCfg->lpBinaryPathName);
                                    if (!exePath.empty() && IsPathEqualOrUnder(exePath, targetPath)) {
                                        matchesTarget = true;
                                        outOwnedServices.insert(svcName);
                                    }
                                }
                            }
                            CloseServiceHandle(hSvc);
                        }

                        if (matchesTarget) {
                            lockingServices.insert(svcName);
                        }
                    }
                }
            }
            CloseServiceHandle(hScm);
        }

        // 3. Query Windows Restart Manager on locked files to catch external processes/services holding handles
        std::vector<std::wstring> candidateFiles = CollectLockedCandidateFiles(targetPath, isFolder);
        QueryRestartManagerLocks(candidateFiles, lockingPids, lockingServices);

        bool acted = false;

        // 4. Stop locking services cleanly before killing processes so SCM does not restart them
        if (!lockingServices.empty()) {
            SC_HANDLE hStopScm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
            if (hStopScm) {
                std::set<std::wstring> visited;
                for (const auto& svcName : lockingServices) {
                    if (StopSingleServiceAndWait(hStopScm, svcName, visited)) {
                        acted = true;
                    }
                }
                CloseServiceHandle(hStopScm);
            }
        }

        // 5. Terminate any remaining locking processes
        if (!lockingPids.empty()) {
            if (TerminateLockingProcesses(lockingPids)) {
                acted = true;
            }
        }

        if (acted) {
            Sleep(150);
        }
        return acted;
    }

    void DeleteOwnedServicesIfBinaryRemoved(const std::set<std::wstring>& ownedServices) {
        if (ownedServices.empty()) return;

        SC_HANDLE hScm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (!hScm) return;

        for (const auto& svcName : ownedServices) {
            if (IsProtectedService(svcName)) continue;
            SC_HANDLE hSvc = OpenServiceW(hScm, svcName.c_str(), DELETE);
            if (hSvc) {
                DeleteService(hSvc);
                CloseServiceHandle(hSvc);
            }
        }
        CloseServiceHandle(hScm);
    }

    void ClearReadOnlyAttributes(const std::wstring& path, bool isFolder) {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!isFolder) return;

        std::error_code ec;
        for (fs::recursive_directory_iterator it(path, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            SetFileAttributesW(it->path().c_str(), FILE_ATTRIBUTE_NORMAL);
        }
    }

    bool ScheduleDeleteOnReboot(const std::wstring& path, bool isFolder) {
        if (!isFolder) {
            return MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT) != FALSE;
        }

        std::vector<std::wstring> files;
        std::vector<std::wstring> dirs;
        std::error_code ec;

        for (fs::recursive_directory_iterator it(path, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::error_code entryEc;
            if (it->is_directory(entryEc)) {
                dirs.push_back(it->path().wstring());
            } else {
                files.push_back(it->path().wstring());
            }
        }

        bool allScheduled = true;
        for (const auto& f : files) {
            if (!MoveFileExW(f.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) {
                allScheduled = false;
            }
        }

        // MoveFileExW requires directories to be empty when smss.exe removes them,
        // so schedule deepest subdirectories first and the root directory last.
        std::sort(dirs.begin(), dirs.end(), [](const std::wstring& a, const std::wstring& b) {
            return a.size() > b.size();
        });
        for (const auto& d : dirs) {
            if (!MoveFileExW(d.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) {
                allScheduled = false;
            }
        }
        if (!MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) {
            allScheduled = false;
        }

        return allScheduled;
    }

    bool RunCommandHidden(const std::wstring& cmd, DWORD timeoutMs = 15000) {
        STARTUPINFOW si = { sizeof(si) };
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi = { 0 };

        std::vector<wchar_t> cmdBuf(cmd.length() + 1, 0);
        wcsncpy_s(cmdBuf.data(), cmdBuf.size(), cmd.c_str(), cmd.length());

        if (!CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            return false;
        }

        WaitForSingleObject(pi.hProcess, timeoutMs);
        DWORD exitCode = 0;
        GetExitCodeProcess(pi.hProcess, &exitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return (exitCode == 0);
    }

    bool DeletePathWithPrivileges(const std::wstring& path, bool isFolder) {
        std::wstring takeown = isFolder
            ? (L"takeown.exe /f \"" + path + L"\" /r /d y")
            : (L"takeown.exe /f \"" + path + L"\"");
        RunCommandHidden(takeown, 12000);

        std::wstring icacls = isFolder
            ? (L"icacls.exe \"" + path + L"\" /grant *S-1-5-32-544:F /t /c /q")
            : (L"icacls.exe \"" + path + L"\" /grant *S-1-5-32-544:F /c /q");
        RunCommandHidden(icacls, 12000);

        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        std::error_code ec;
        if (isFolder) fs::remove_all(path, ec);
        else fs::remove(path, ec);
        std::error_code existsEc;
        return !fs::exists(path, existsEc);
    }

    bool DeleteWindowsAppsPackageFolder(const std::wstring& folderPath) {
        // 1. Extract package identifier / base name
        size_t lastSlash = folderPath.find_last_of(L"\\/");
        std::wstring pkgFolder = (lastSlash != std::wstring::npos) ? folderPath.substr(lastSlash + 1) : folderPath;

        size_t under = pkgFolder.find(L'_');
        std::wstring pkgName = (under != std::wstring::npos) ? pkgFolder.substr(0, under) : pkgFolder;

        // 2. Run PowerShell AppX package and provisioned package removal (exact match + Base64 encoded)
        auto escapePsSingleQuoted = [](const std::wstring& s) {
            std::wstring out;
            out.reserve(s.size());
            for (wchar_t ch : s) {
                if (ch == L'\'') out += L"''";
                else out += ch;
            }
            return out;
        };
        auto encodePsBase64 = [](const std::wstring& script) {
            static constexpr wchar_t kB64[] = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::vector<uint8_t> bytes;
            bytes.reserve(script.size() * 2);
            for (wchar_t ch : script) {
                uint16_t u = static_cast<uint16_t>(ch);
                bytes.push_back(static_cast<uint8_t>(u & 0xFF));
                bytes.push_back(static_cast<uint8_t>((u >> 8) & 0xFF));
            }
            std::wstring out;
            out.reserve(((bytes.size() + 2) / 3) * 4);
            for (size_t i = 0; i < bytes.size(); i += 3) {
                uint32_t b0 = bytes[i];
                uint32_t b1 = (i + 1 < bytes.size()) ? bytes[i + 1] : 0;
                uint32_t b2 = (i + 2 < bytes.size()) ? bytes[i + 2] : 0;
                uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
                out.push_back(kB64[(triple >> 18) & 0x3F]);
                out.push_back(kB64[(triple >> 12) & 0x3F]);
                out.push_back((i + 1 < bytes.size()) ? kB64[(triple >> 6) & 0x3F] : L'=');
                out.push_back((i + 2 < bytes.size()) ? kB64[triple & 0x3F] : L'=');
            }
            return out;
        };

        std::wstring escPkgFolder = escapePsSingleQuoted(pkgFolder);
        std::wstring escPkgName = escapePsSingleQuoted(pkgName);
        std::wstring psScript =
            L"Get-AppxPackage -AllUsers | Where-Object { $_.PackageFullName -eq '" + escPkgFolder +
            L"' -or $_.Name -eq '" + escPkgName +
            L"' } | Remove-AppxPackage -AllUsers -ErrorAction SilentlyContinue; "
            L"Get-AppxProvisionedPackage -Online | Where-Object { $_.PackageName -eq '" + escPkgFolder +
            L"' -or $_.DisplayName -eq '" + escPkgName +
            L"' } | Remove-AppxProvisionedPackage -Online -ErrorAction SilentlyContinue";

        std::wstring psCmd = L"powershell.exe -NoProfile -NonInteractive -WindowStyle Hidden -EncodedCommand " + encodePsBase64(psScript);
        RunCommandHidden(psCmd, 35000);

        // 3. If folder still exists on disk, unlock any running processes/services, then take ownership and remove it
        std::error_code ec;
        if (fs::exists(folderPath, ec)) {
            std::set<std::wstring> ownedServices;
            UnlockPathForDeletion(folderPath, true, ownedServices);
            bool removed = DeletePathWithPrivileges(folderPath, true);
            if (removed) {
                DeleteOwnedServicesIfBinaryRemoved(ownedServices);
            }
            return removed;
        }

        return true;
    }
}

bool Cleaner::DeleteSelectedItems(std::vector<LeftoverItem>& items, std::vector<std::wstring>& errors) {
    bool allSuccess = true;

    for (auto& item : items) {
        if (!item.selected) continue;

        if (item.type == LeftoverType::Folder || item.type == LeftoverType::File) {
            std::error_code ec;
            if (!fs::exists(item.fullPath, ec)) {
                continue; // Already removed
            }

            // Check if this is a WindowsApps directory
            std::wstring lowerPath = item.fullPath;
            std::transform(lowerPath.begin(), lowerPath.end(), lowerPath.begin(), ::towlower);
            bool isWinApps = (lowerPath.find(L"\\windowsapps\\") != std::wstring::npos) ||
                             (item.displayType == L"WindowsApps Package");

            if (isWinApps && item.type == LeftoverType::Folder) {
                if (!DeleteWindowsAppsPackageFolder(item.fullPath)) {
                    errors.push_back(L"Failed to delete WindowsApps package folder: " + item.fullPath);
                    allSuccess = false;
                }
                continue;
            }

            bool isFolder = (item.type == LeftoverType::Folder);

            // Remove read-only attributes if set
            ClearReadOnlyAttributes(item.fullPath, isFolder);

            // Attempt safe removal to Recycle Bin first
            bool deleted = SafeDeleteToRecycleBin(item.fullPath);

            // If Recycle Bin deletion failed (e.g. file/folder in use by a background service or process),
            // unlock any running processes/services using this path and retry Recycle Bin first.
            std::set<std::wstring> ownedServices;
            if (!deleted) {
                if (UnlockPathForDeletion(item.fullPath, isFolder, ownedServices)) {
                    ClearReadOnlyAttributes(item.fullPath, isFolder);
                    deleted = SafeDeleteToRecycleBin(item.fullPath);
                }
            }

            // Fallback to direct removal if Recycle Bin still failed
            std::error_code opEc;
            if (!deleted && fs::exists(item.fullPath, ec)) {
                auto tryDirectRemove = [&](std::error_code& removeOpEc) {
                    removeOpEc.clear();
                    if (isFolder) {
                        fs::remove_all(item.fullPath, removeOpEc);
                    } else {
                        fs::remove(item.fullPath, removeOpEc);
                    }
                    std::error_code existsEc;
                    return !fs::exists(item.fullPath, existsEc);
                };

                deleted = tryDirectRemove(opEc);

                // Retry unlock + direct removal only while processes/services are actively being unlocked
                if (!deleted) {
                    for (int attempt = 0; attempt < 2 && !deleted; ++attempt) {
                        if (!UnlockPathForDeletion(item.fullPath, isFolder, ownedServices)) {
                            break;
                        }
                        ClearReadOnlyAttributes(item.fullPath, isFolder);
                        deleted = tryDirectRemove(opEc);
                        if (!deleted) {
                            Sleep(150);
                        }
                    }
                }

                // Try elevated takeown/icacls fallback if access denied (Error 5)
                if (!deleted && opEc.value() == ERROR_ACCESS_DENIED) {
                    deleted = DeletePathWithPrivileges(item.fullPath, isFolder);
                }
            } else {
                deleted = !fs::exists(item.fullPath, ec);
            }

            if (deleted) {
                DeleteOwnedServicesIfBinaryRemoved(ownedServices);
            } else {
                if (ScheduleDeleteOnReboot(item.fullPath, isFolder)) {
                    errors.push_back(L"In use by system; scheduled for removal on next restart: " + item.fullPath);
                } else {
                    errors.push_back(L"Failed to delete file/folder: " + item.fullPath + L" (" + std::to_wstring(opEc.value()) + L")");
                }
                allSuccess = false;
            }
        } else if (item.type == LeftoverType::RegistryKey) {
            if (item.regRoot != nullptr && !item.regSubKey.empty()) {
                // Find parent and child key name
                size_t lastSlash = item.regSubKey.find_last_of(L'\\');
                if (lastSlash != std::wstring::npos) {
                    std::wstring parentPath = item.regSubKey.substr(0, lastSlash);
                    std::wstring subKeyName = item.regSubKey.substr(lastSlash + 1);

                    HKEY hParent = nullptr;
                    REGSAM accessSam = KEY_ALL_ACCESS;
                    if (item.regSam != 0) {
                        accessSam |= item.regSam;
                    }

                    LONG openRes = RegOpenKeyExW(item.regRoot, parentPath.c_str(), 0, accessSam, &hParent);
                    if (openRes == ERROR_SUCCESS) {
                        LONG delRes = RegDeleteTreeW(hParent, subKeyName.c_str());
                        RegCloseKey(hParent);

                        if (delRes != ERROR_SUCCESS && delRes != ERROR_FILE_NOT_FOUND) {
                            errors.push_back(L"Failed to delete registry key: " + item.fullPath + L" (Error: " + std::to_wstring(delRes) + L")");
                            allSuccess = false;
                        }
                    } else {
                        // Try direct deletion
                        LONG status = RegDeleteTreeW(item.regRoot, item.regSubKey.c_str());
                        if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND) {
                            errors.push_back(L"Failed to delete registry key: " + item.fullPath + L" (Error: " + std::to_wstring(status) + L")");
                            allSuccess = false;
                        }
                    }
                }
            }
        } else if (item.type == LeftoverType::RegistryValue) {
            if (item.regRoot != nullptr && !item.regSubKey.empty() && !item.regValueName.empty()) {
                HKEY hKey = nullptr;
                REGSAM accessSam = KEY_SET_VALUE;
                if (item.regSam != 0) accessSam |= item.regSam;
                LONG openRes = RegOpenKeyExW(item.regRoot, item.regSubKey.c_str(), 0, accessSam, &hKey);
                if (openRes == ERROR_SUCCESS) {
                    LONG delRes = RegDeleteValueW(hKey, item.regValueName.c_str());
                    RegCloseKey(hKey);
                    if (delRes != ERROR_SUCCESS && delRes != ERROR_FILE_NOT_FOUND) {
                        errors.push_back(L"Failed to delete registry value: " + item.fullPath + L" (Error: " + std::to_wstring(delRes) + L")");
                        allSuccess = false;
                    }
                } else if (openRes != ERROR_FILE_NOT_FOUND) {
                    errors.push_back(L"Failed to open registry key for value removal: " + item.fullPath + L" (Error: " + std::to_wstring(openRes) + L")");
                    allSuccess = false;
                }
            }
        }
    }

    return allSuccess;
}
