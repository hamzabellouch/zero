#include "../process_engine.h"

#if defined(__linux__) || !defined(_WIN32) && !defined(__APPLE__)

#include <fstream>
#include <sstream>
#include <filesystem>
#include <unordered_map>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <thread>
#include <csignal>
#include <cctype>
#include <unistd.h>
#include <sys/types.h>

namespace fs = std::filesystem;

namespace ZeroCore {

    namespace {
        bool IsWholeBlockDevice(const std::string& name) {
            if (name.rfind("loop", 0) == 0 || name.rfind("ram", 0) == 0 ||
                name.rfind("dm-", 0) == 0 || name.rfind("sr", 0) == 0) {
                return false;
            }
            if (name.rfind("nvme", 0) == 0) {
                // Whole NVMe disk looks like "nvme0n1"; partitions add "p1", "p2", etc.
                auto pPos = name.find('p', name.find('n'));
                return pPos == std::string::npos;
            }
            if ((name.rfind("sd", 0) == 0 || name.rfind("vd", 0) == 0 ||
                 name.rfind("hd", 0) == 0 || name.rfind("xvd", 0) == 0) &&
                !name.empty() && std::isalpha(static_cast<unsigned char>(name.back()))) {
                return true;
            }
            return false;
        }

        uint64_t ReadNicLinkSpeedBytesPerSec(const std::string& iface) {
            std::ifstream f("/sys/class/net/" + iface + "/speed");
            long long mbps = 0;
            if (f >> mbps && mbps > 0) {
                return static_cast<uint64_t>(mbps) * 1000ULL * 1000ULL / 8ULL;
            }
            // Fallback assumption: 100 Mbps
            return 100ULL * 1000ULL * 1000ULL / 8ULL;
        }
    }

    class LinuxProcessEngine : public IProcessEngine {
    public:
        LinuxProcessEngine() {
            m_numCores = sysconf(_SC_NPROCESSORS_ONLN);
            if (m_numCores <= 0) m_numCores = 1;
            m_clockTicks = sysconf(_SC_CLK_TCK);
            if (m_clockTicks <= 0) m_clockTicks = 100;
        }

        void UpdateSnapshot() override {
            auto now = std::chrono::steady_clock::now();
            uint64_t nowMs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count()
            );

            CalculateSystemStats(nowMs);

            struct RawProc {
                uint32_t pid = 0;
                std::wstring name;
                std::wstring exeName;
                std::wstring fullPath;
                double cpuPercent = 0.0;
                uint64_t memoryBytes = 0;
                double diskBytesPerSec = 0.0;
                double netBytesPerSec = 0.0;
            };

            std::vector<RawProc> rawList;
            std::unordered_map<uint32_t, PrevData> newPrev;

            std::error_code procEc;
            for (fs::directory_iterator it("/proc", fs::directory_options::skip_permission_denied, procEc), end;
                 !procEc && it != end; it.increment(procEc)) {
                const auto& entry = *it;
                std::error_code entryEc;
                if (!entry.is_directory(entryEc)) continue;
                std::string stem = entry.path().filename().string();
                if (stem.empty() || !std::all_of(stem.begin(), stem.end(),
                    [](unsigned char c) { return std::isdigit(c) != 0; })) {
                    continue;
                }

                uint32_t pid = 0;
                try {
                    pid = static_cast<uint32_t>(std::stoul(stem));
                } catch (...) {
                    continue;
                }
                std::string procPath = "/proc/" + stem;

                RawProc proc;
                proc.pid = pid;

                // 1. Name & Full path
                char exeBuf[4096] = { 0 };
                ssize_t len = readlink((procPath + "/exe").c_str(), exeBuf, sizeof(exeBuf) - 1);
                if (len > 0) {
                    std::string full(exeBuf, static_cast<size_t>(len));
                    const std::string deletedSuffix = " (deleted)";
                    if (full.size() > deletedSuffix.size() &&
                        full.compare(full.size() - deletedSuffix.size(), deletedSuffix.size(), deletedSuffix) == 0) {
                        full.erase(full.size() - deletedSuffix.size());
                    }
                    proc.fullPath = Utf8ToWstring(full);
                    std::string exe = fs::path(full).filename().string();
                    proc.exeName = Utf8ToWstring(exe);
                    proc.name = proc.exeName;
                } else {
                    std::ifstream commFile(procPath + "/comm");
                    std::string comm;
                    if (std::getline(commFile, comm)) {
                        while (!comm.empty() && (comm.back() == '\n' || comm.back() == '\r')) comm.pop_back();
                        proc.name = Utf8ToWstring(comm);
                        proc.exeName = proc.name;
                    }
                }
                if (proc.name.empty()) continue;

                // 2. Memory (VmRSS from /proc/[pid]/status)
                std::ifstream statusFile(procPath + "/status");
                std::string line;
                while (std::getline(statusFile, line)) {
                    if (line.rfind("VmRSS:", 0) == 0) {
                        std::stringstream ss(line.substr(6));
                        uint64_t kb = 0;
                        if (ss >> kb) {
                            proc.memoryBytes = kb * 1024ULL;
                        }
                        break;
                    }
                }

                // 3. CPU (utime + stime from /proc/[pid]/stat)
                std::ifstream statFile(procPath + "/stat");
                std::string statStr;
                uint64_t totalTicks = 0;
                if (std::getline(statFile, statStr)) {
                    auto rparen = statStr.rfind(')');
                    if (rparen != std::string::npos && rparen + 2 < statStr.length()) {
                        std::stringstream ss(statStr.substr(rparen + 2));
                        char state;
                        int ppid, pgrp, session, tty_nr, tpgid;
                        unsigned flags;
                        uint64_t minflt, cminflt, majflt, cmajflt, utime, stime;
                        if (ss >> state >> ppid >> pgrp >> session >> tty_nr >> tpgid >> flags
                               >> minflt >> cminflt >> majflt >> cmajflt >> utime >> stime) {
                            totalTicks = utime + stime;
                        }
                    }
                }

                // 4. Disk I/O from /proc/[pid]/io (readable for current user's processes or as root)
                uint64_t diskTotalBytes = 0;
                std::ifstream ioFile(procPath + "/io");
                while (std::getline(ioFile, line)) {
                    try {
                        if (line.rfind("read_bytes:", 0) == 0) {
                            diskTotalBytes += std::stoull(line.substr(11));
                        } else if (line.rfind("write_bytes:", 0) == 0) {
                            diskTotalBytes += std::stoull(line.substr(12));
                        }
                    } catch (...) {}
                }

                PrevData pd;
                pd.cpuTicks = totalTicks;
                pd.diskBytes = diskTotalBytes;
                pd.timestampMs = nowMs;

                auto itPrev = m_prevData.find(pid);
                if (itPrev != m_prevData.end() && nowMs > itPrev->second.timestampMs) {
                    double deltaSec = static_cast<double>(nowMs - itPrev->second.timestampMs) / 1000.0;
                    if (deltaSec > 0.05) {
                        if (totalTicks >= itPrev->second.cpuTicks) {
                            uint64_t deltaTicks = totalTicks - itPrev->second.cpuTicks;
                            double procSeconds = static_cast<double>(deltaTicks) / static_cast<double>(m_clockTicks);
                            proc.cpuPercent = std::clamp(
                                (procSeconds / deltaSec / static_cast<double>(m_numCores)) * 100.0, 0.0, 100.0
                            );
                        }
                        if (diskTotalBytes >= itPrev->second.diskBytes) {
                            proc.diskBytesPerSec = static_cast<double>(diskTotalBytes - itPrev->second.diskBytes) / deltaSec;
                        }
                    }
                }

                newPrev[pid] = pd;
                rawList.push_back(std::move(proc));
            }

            m_prevData = std::move(newPrev);

            // Grouping by name
            std::unordered_map<std::wstring, size_t> groupMap;
            std::vector<ProcessInfo> grouped;

            for (const auto& r : rawList) {
                auto it = groupMap.find(r.name);
                if (it != groupMap.end()) {
                    size_t idx = it->second;
                    grouped[idx].instanceCount++;
                    grouped[idx].pids.push_back(r.pid);
                    grouped[idx].cpuPercent += r.cpuPercent;
                    grouped[idx].memoryBytes += r.memoryBytes;
                    grouped[idx].diskBytesPerSec += r.diskBytesPerSec;
                    if (grouped[idx].fullPath.empty() && !r.fullPath.empty()) {
                        grouped[idx].fullPath = r.fullPath;
                    }
                } else {
                    ProcessInfo item;
                    item.pid = r.pid;
                    item.pids.push_back(r.pid);
                    item.name = r.name;
                    item.exeName = r.exeName;
                    item.fullPath = r.fullPath;
                    item.instanceCount = 1;
                    item.cpuPercent = r.cpuPercent;
                    item.memoryBytes = r.memoryBytes;
                    item.diskBytesPerSec = r.diskBytesPerSec;
                    groupMap[r.name] = grouped.size();
                    grouped.push_back(std::move(item));
                }
            }

            for (auto& item : grouped) {
                item.cpuText = FormatPercent(item.cpuPercent);
                item.memoryText = FormatMemory(item.memoryBytes);
                item.diskText = FormatDiskRate(item.diskBytesPerSec);
                item.networkText = FormatNetworkRate(item.netBytesPerSec);
            }

            m_processes = std::move(grouped);
        }

        std::vector<ProcessInfo> GetProcesses() const override { return m_processes; }
        SystemStats GetSystemStats() const override { return m_sysStats; }

        bool TerminateProcessGroup(const ProcessInfo& proc) override {
            bool anySignaled = false;
            std::vector<pid_t> remaining;
            for (uint32_t pid : proc.pids) {
                if (pid <= 1) continue;
                pid_t p = static_cast<pid_t>(pid);
                if (kill(p, SIGTERM) == 0) {
                    anySignaled = true;
                    remaining.push_back(p);
                }
            }
            if (remaining.empty()) return false;

            // Give processes up to 300 ms to exit cleanly before escalating to SIGKILL
            for (int step = 0; step < 6 && !remaining.empty(); ++step) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                std::vector<pid_t> stillAlive;
                for (pid_t p : remaining) {
                    if (kill(p, 0) == 0) stillAlive.push_back(p);
                }
                remaining.swap(stillAlive);
            }
            for (pid_t p : remaining) {
                kill(p, SIGKILL);
            }
            return anySignaled;
        }

    private:
        struct PrevData {
            uint64_t cpuTicks = 0;
            uint64_t diskBytes = 0;
            uint64_t timestampMs = 0;
        };
        std::unordered_map<uint32_t, PrevData> m_prevData;
        std::vector<ProcessInfo> m_processes;
        SystemStats m_sysStats;
        long m_numCores = 1;
        long m_clockTicks = 100;
        uint64_t m_prevSysTotal = 0;
        uint64_t m_prevSysIdle = 0;
        uint64_t m_prevDiskBusyMs = 0;
        uint64_t m_prevNetBytes = 0;
        uint64_t m_prevStatsMs = 0;

        void CalculateSystemStats(uint64_t nowMs) {
            // 1. CPU
            std::ifstream statFile("/proc/stat");
            std::string line;
            if (std::getline(statFile, line) && line.rfind("cpu ", 0) == 0) {
                std::stringstream ss(line.substr(4));
                uint64_t user, nice, system, idle, iowait, irq, softirq, steal;
                if (ss >> user >> nice >> system >> idle >> iowait >> irq >> softirq >> steal) {
                    uint64_t total = user + nice + system + idle + iowait + irq + softirq + steal;
                    uint64_t idleTotal = idle + iowait;

                    if (m_prevSysTotal != 0 && total > m_prevSysTotal) {
                        uint64_t dTotal = total - m_prevSysTotal;
                        uint64_t dIdle = idleTotal - m_prevSysIdle;
                        if (dTotal >= dIdle) {
                            m_sysStats.totalCpuPercent = std::clamp(
                                static_cast<double>(dTotal - dIdle) / static_cast<double>(dTotal) * 100.0,
                                0.0, 100.0
                            );
                        }
                    }
                    m_prevSysTotal = total;
                    m_prevSysIdle = idleTotal;
                }
            }

            // 2. Memory
            std::ifstream memFile("/proc/meminfo");
            uint64_t memTotalKb = 0, memAvailKb = 0;
            while (std::getline(memFile, line)) {
                if (line.rfind("MemTotal:", 0) == 0) {
                    std::stringstream ss(line.substr(9));
                    ss >> memTotalKb;
                } else if (line.rfind("MemAvailable:", 0) == 0) {
                    std::stringstream ss(line.substr(13));
                    ss >> memAvailKb;
                }
            }
            if (memTotalKb > 0) {
                m_sysStats.totalPhysMemBytes = memTotalKb * 1024ULL;
                m_sysStats.usedPhysMemBytes = (memTotalKb >= memAvailKb ? (memTotalKb - memAvailKb) : 0) * 1024ULL;
                m_sysStats.totalMemoryPercent =
                    (static_cast<double>(m_sysStats.usedPhysMemBytes) / static_cast<double>(m_sysStats.totalPhysMemBytes)) * 100.0;
            }

            // 3. System-wide Disk active % (/proc/diskstats field 13 = ms spent doing I/O)
            uint64_t diskBusyMs = 0;
            std::ifstream diskFile("/proc/diskstats");
            while (std::getline(diskFile, line)) {
                std::stringstream ss(line);
                uint64_t major = 0, minor = 0;
                std::string devName;
                if (!(ss >> major >> minor >> devName)) continue;
                if (!IsWholeBlockDevice(devName)) continue;
                uint64_t fields[10] = { 0 };
                bool ok = true;
                for (int i = 0; i < 10; ++i) {
                    if (!(ss >> fields[i])) { ok = false; break; }
                }
                if (ok) diskBusyMs += fields[9];
            }

            // 4. System-wide Network utilization % (/proc/net/dev excluding loopback)
            uint64_t totalNetBytes = 0;
            uint64_t maxLinkBytesPerSec = 0;
            std::ifstream netFile("/proc/net/dev");
            while (std::getline(netFile, line)) {
                auto colon = line.find(':');
                if (colon == std::string::npos) continue;
                std::string iface = line.substr(0, colon);
                size_t first = iface.find_first_not_of(" \t");
                if (first == std::string::npos) continue;
                iface = iface.substr(first);
                if (iface == "lo") continue;

                std::stringstream ss(line.substr(colon + 1));
                uint64_t rxBytes = 0, rxPkts = 0, rxErrs = 0, rxDrop = 0, rxFifo = 0, rxFrame = 0, rxComp = 0, rxMulti = 0;
                uint64_t txBytes = 0;
                if (ss >> rxBytes >> rxPkts >> rxErrs >> rxDrop >> rxFifo >> rxFrame >> rxComp >> rxMulti >> txBytes) {
                    totalNetBytes += rxBytes + txBytes;
                    maxLinkBytesPerSec += ReadNicLinkSpeedBytesPerSec(iface);
                }
            }

            if (m_prevStatsMs != 0 && nowMs > m_prevStatsMs) {
                double deltaMs = static_cast<double>(nowMs - m_prevStatsMs);
                double deltaSec = deltaMs / 1000.0;
                if (deltaSec > 0.05) {
                    if (diskBusyMs >= m_prevDiskBusyMs) {
                        double dBusy = static_cast<double>(diskBusyMs - m_prevDiskBusyMs);
                        m_sysStats.totalDiskPercent = std::clamp((dBusy / deltaMs) * 100.0, 0.0, 100.0);
                    }
                    if (totalNetBytes >= m_prevNetBytes && maxLinkBytesPerSec > 0) {
                        double bytesPerSec = static_cast<double>(totalNetBytes - m_prevNetBytes) / deltaSec;
                        m_sysStats.totalNetPercent = std::clamp((bytesPerSec / static_cast<double>(maxLinkBytesPerSec)) * 100.0, 0.0, 100.0);
                    }
                }
            }

            m_prevDiskBusyMs = diskBusyMs;
            m_prevNetBytes = totalNetBytes;
            m_prevStatsMs = nowMs;
        }
    };

    std::unique_ptr<IProcessEngine> IProcessEngine::CreatePlatformEngine() {
        return std::make_unique<LinuxProcessEngine>();
    }

} // namespace ZeroCore

#endif
