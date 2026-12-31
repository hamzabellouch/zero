#pragma once

#include <string>
#include <vector>
#include <cstdint>
#include <cstdlib>

#if defined(_WIN32)
    #include <wchar.h>
#else
    #include <cwchar>
    #include <wctype.h>
    #ifndef _wcsicmp
    #define _wcsicmp wcscasecmp
    #endif
#endif

namespace ZeroCore {

    inline std::wstring Utf8ToWstring(const std::string& str) {
        if (str.empty()) return L"";
        std::wstring out;
        out.reserve(str.size());
        size_t i = 0;
        const size_t n = str.size();
        while (i < n) {
            uint32_t cp = 0;
            unsigned char c = static_cast<unsigned char>(str[i]);
            if (c < 0x80) {
                cp = c;
                ++i;
            } else if ((c & 0xE0) == 0xC0 && i + 1 < n) {
                unsigned char c1 = static_cast<unsigned char>(str[i + 1]);
                if ((c1 & 0xC0) == 0x80) {
                    cp = ((c & 0x1F) << 6) | (c1 & 0x3F);
                    i += 2;
                } else {
                    cp = 0xFFFD;
                    ++i;
                }
            } else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
                unsigned char c1 = static_cast<unsigned char>(str[i + 1]);
                unsigned char c2 = static_cast<unsigned char>(str[i + 2]);
                if ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80) {
                    cp = ((c & 0x0F) << 12) | ((c1 & 0x3F) << 6) | (c2 & 0x3F);
                    i += 3;
                } else {
                    cp = 0xFFFD;
                    ++i;
                }
            } else if ((c & 0xF8) == 0xF0 && i + 3 < n) {
                unsigned char c1 = static_cast<unsigned char>(str[i + 1]);
                unsigned char c2 = static_cast<unsigned char>(str[i + 2]);
                unsigned char c3 = static_cast<unsigned char>(str[i + 3]);
                if ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80 && (c3 & 0xC0) == 0x80) {
                    cp = ((c & 0x07) << 18) | ((c1 & 0x3F) << 12) | ((c2 & 0x3F) << 6) | (c3 & 0x3F);
                    i += 4;
                } else {
                    cp = 0xFFFD;
                    ++i;
                }
            } else {
                cp = 0xFFFD;
                ++i;
            }
#if WCHAR_MAX <= 0xFFFF
            if (cp <= 0xFFFF) {
                out.push_back(static_cast<wchar_t>(cp));
            } else {
                cp -= 0x10000;
                out.push_back(static_cast<wchar_t>(0xD800 | (cp >> 10)));
                out.push_back(static_cast<wchar_t>(0xDC00 | (cp & 0x3FF)));
            }
#else
            out.push_back(static_cast<wchar_t>(cp));
#endif
        }
        return out;
    }

    inline std::string WstringToUtf8(const std::wstring& wstr) {
        if (wstr.empty()) return "";
        std::string out;
        out.reserve(wstr.size() * 2);
        const size_t n = wstr.size();
        for (size_t i = 0; i < n; ++i) {
            uint32_t cp = static_cast<uint32_t>(wstr[i]);
#if WCHAR_MAX <= 0xFFFF
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n) {
                uint32_t lo = static_cast<uint32_t>(wstr[i + 1]);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                    ++i;
                }
            }
#endif
            if (cp < 0x80) {
                out.push_back(static_cast<char>(cp));
            } else if (cp < 0x800) {
                out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else if (cp < 0x10000) {
                out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
                out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
        }
        return out;
    }

    enum class OSType {
        Windows,
        Linux,
        macOS
    };

    enum class AppType {
        Desktop,
        SystemPackage,    // MSIX / Windows Store, APT/RPM/Pacman, PKG
        Sandboxed         // Flatpak, Snap, Mac App Store
    };

    struct AppInfo {
        std::string id;
        std::wstring displayName;
        std::wstring version;
        std::wstring publisher;
        std::wstring installDate;
        uint64_t installDateSortKey = 0;
        std::wstring installLocation;
        uint64_t estimatedSizeBytes = 0;
        std::wstring sizeFormatted;
        std::wstring iconPath;
        AppType type = AppType::Desktop;
        std::wstring uninstallString;
        bool isStoreApp = false;
        bool show32BitTag = false;
    };

    struct ProcessInfo {
        uint32_t pid = 0;
        std::vector<uint32_t> pids;
        std::wstring name;
        std::wstring exeName;
        std::wstring fullPath;
        int instanceCount = 1;
        std::wstring iconPath;

        double cpuPercent = 0.0;
        uint64_t memoryBytes = 0;
        double diskBytesPerSec = 0.0;
        double netBytesPerSec = 0.0;

        std::wstring cpuText;
        std::wstring memoryText;
        std::wstring diskText;
        std::wstring networkText;
    };

    struct SystemStats {
        double totalCpuPercent = 0.0;
        double totalMemoryPercent = 0.0;
        double totalDiskPercent = 0.0;
        double totalNetPercent = 0.0;
        uint64_t totalPhysMemBytes = 0;
        uint64_t usedPhysMemBytes = 0;
    };

    enum class LeftoverType {
        File,
        Folder,
        RegistryKey,
        Configuration
    };

    struct LeftoverItem {
        LeftoverType type = LeftoverType::File;
        std::wstring path;
        std::wstring detail;
        uint64_t sizeBytes = 0;
        bool selected = true;
    };

} // namespace ZeroCore
