#include "../process_engine.h"

#if defined(__APPLE__)

#include <vector>
#include <unordered_map>
#include <string>
#include <algorithm>
#include <chrono>
#include <thread>
#include <csignal>
#include <unistd.h>
#include <libproc.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <mach/mach.h>
#include <mach/mach_host.h>
#include <mach/processor_info.h>

namespace ZeroCore {

    namespace {
        std::string ExtractEnclosingAppBundle(const std::string& fullPath) {
            const std::string marker = ".app/";
            auto pos = fullPath.find(marker);
            if (pos != std::string::npos) {
                return fullPath.substr(0, pos + 4);
            }
            if (fullPath.size() > 4 && fullPath.compare(fullPath.size() - 4, 4, ".app") == 0) {
                return fullPath;
            }
            return "";
        }
    }

    class MacProcessEngine : public IProcessEngine {
    public:
        MacProcessEngine() {
            int mib[2] = { CTL_HW, HW_NCPU };
            int ncpu = 1;
            size_t len = sizeof(ncpu);
            if (sysctl(mib, 2, &ncpu, &len, nullptr, 0) == 0 && ncpu > 0) {
                m_numCores = ncpu;
            }
        }

        void UpdateSnapshot() override {
            CalculateSystemStats();

            auto now = std::chrono::steady_clock::now();
            uint64_t nowMs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count()
            );

            int numPids = proc_listallpids(nullptr, 0);
            if (numPids <= 0) return;

            std::vector<pid_t> pids(static_cast<size_t>(numPids) + 64);
            int bytesReturned = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
            if (bytesReturned <= 0) return;
            int count = bytesReturned / static_cast<int>(sizeof(pid_t));

            struct RawProc {
                uint32_t pid = 0;
                std::wstring name;
                std::wstring exeName;
                std::wstring fullPath;
                std::wstring iconPath;
                double cpuPercent = 0.0;
                uint64_t memoryBytes = 0;
                double diskBytesPerSec = 0.0;
                double netBytesPerSec = 0.0;
            };

            std::vector<RawProc> rawList;
            std::unordered_map<uint32_t, PrevData> newPrev;

            for (int i = 0; i < count; ++i) {
                pid_t pid = pids[static_cast<size_t>(i)];
                if (pid <= 0) continue;

                char pathBuf[PROC_PIDPATHINFO_MAXSIZE] = { 0 };
                char nameBuf[256] = { 0 };

                proc_pidpath(pid, pathBuf, sizeof(pathBuf));
                proc_name(pid, nameBuf, sizeof(nameBuf));

                std::string sName = (nameBuf[0] != '\0') ? nameBuf : "";
                std::string pStr(pathBuf);
                if (sName.empty() && !pStr.empty()) {
                    auto pos = pStr.rfind('/');
                    sName = (pos != std::string::npos) ? pStr.substr(pos + 1) : pStr;
                }
                if (sName.empty()) continue;

                struct proc_taskinfo ti{};
                uint64_t totalTimeNs = 0;
                uint64_t rssBytes = 0;
                if (proc_pidinfo(pid, PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) == static_cast<int>(sizeof(ti))) {
                    totalTimeNs = ti.pti_total_user + ti.pti_total_system;
                    rssBytes = ti.pti_resident_size;
                }

                uint64_t diskTotalBytes = 0;
                struct rusage_info_v2 ri{};
                if (proc_pid_rusage(pid, RUSAGE_INFO_V2, reinterpret_cast<rusage_info_t*>(&ri)) == 0) {
                    diskTotalBytes = ri.ri_diskio_bytesread + ri.ri_diskio_byteswritten;
                }

                RawProc proc;
                proc.pid = static_cast<uint32_t>(pid);
                proc.name = Utf8ToWstring(sName);
                proc.exeName = proc.name;
                proc.fullPath = Utf8ToWstring(pStr);
                std::string bundlePath = ExtractEnclosingAppBundle(pStr);
                if (!bundlePath.empty()) {
                    proc.iconPath = Utf8ToWstring(bundlePath);
                }
                proc.memoryBytes = rssBytes;

                PrevData pd;
                pd.cpuTimeNs = totalTimeNs;
                pd.diskBytes = diskTotalBytes;
                pd.timestampMs = nowMs;

                auto itPrev = m_prevData.find(proc.pid);
                if (itPrev != m_prevData.end() && nowMs > itPrev->second.timestampMs) {
                    double deltaSec = static_cast<double>(nowMs - itPrev->second.timestampMs) / 1000.0;
                    if (deltaSec > 0.05) {
                        if (totalTimeNs >= itPrev->second.cpuTimeNs) {
                            uint64_t deltaNs = totalTimeNs - itPrev->second.cpuTimeNs;
                            double cpuSec = static_cast<double>(deltaNs) / 1e9;
                            proc.cpuPercent = std::clamp(
                                (cpuSec / deltaSec / static_cast<double>(m_numCores)) * 100.0, 0.0, 100.0
                            );
                        }
                        if (diskTotalBytes >= itPrev->second.diskBytes) {
                            proc.diskBytesPerSec = static_cast<double>(diskTotalBytes - itPrev->second.diskBytes) / deltaSec;
                        }
                    }
                }

                newPrev[proc.pid] = pd;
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
                    if (grouped[idx].iconPath.empty() && !r.iconPath.empty()) {
                        grouped[idx].iconPath = r.iconPath;
                    }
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
                    item.iconPath = r.iconPath;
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
            uint64_t cpuTimeNs = 0;
            uint64_t diskBytes = 0;
            uint64_t timestampMs = 0;
        };
        std::unordered_map<uint32_t, PrevData> m_prevData;
        std::vector<ProcessInfo> m_processes;
        SystemStats m_sysStats;
        int m_numCores = 1;
        uint64_t m_prevCpuTotal = 0;
        uint64_t m_prevCpuIdle = 0;

        void CalculateSystemStats() {
            // 1. CPU via host_processor_info
            natural_t cpuCount = 0;
            processor_info_array_t cpuInfo = nullptr;
            mach_msg_type_number_t numCpuInfo = 0;
            if (host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &cpuCount, &cpuInfo, &numCpuInfo) == KERN_SUCCESS) {
                uint64_t totalTicks = 0;
                uint64_t idleTicks = 0;
                for (natural_t i = 0; i < cpuCount; ++i) {
                    uint64_t user = static_cast<uint64_t>(cpuInfo[i * CPU_STATE_MAX + CPU_STATE_USER]);
                    uint64_t sys  = static_cast<uint64_t>(cpuInfo[i * CPU_STATE_MAX + CPU_STATE_SYSTEM]);
                    uint64_t idle = static_cast<uint64_t>(cpuInfo[i * CPU_STATE_MAX + CPU_STATE_IDLE]);
                    uint64_t nice = static_cast<uint64_t>(cpuInfo[i * CPU_STATE_MAX + CPU_STATE_NICE]);
                    totalTicks += user + sys + idle + nice;
                    idleTicks += idle;
                }
                vm_deallocate(mach_task_self(),
                              reinterpret_cast<vm_address_t>(cpuInfo),
                              static_cast<vm_size_t>(numCpuInfo) * sizeof(integer_t));

                if (m_prevCpuTotal != 0 && totalTicks > m_prevCpuTotal) {
                    uint64_t dTotal = totalTicks - m_prevCpuTotal;
                    uint64_t dIdle = (idleTicks >= m_prevCpuIdle) ? (idleTicks - m_prevCpuIdle) : 0;
                    if (dTotal >= dIdle) {
                        m_sysStats.totalCpuPercent = std::clamp(
                            static_cast<double>(dTotal - dIdle) / static_cast<double>(dTotal) * 100.0,
                            0.0, 100.0
                        );
                    }
                }
                m_prevCpuTotal = totalTicks;
                m_prevCpuIdle = idleTicks;
            }

            // 2. Memory via host_statistics64
            mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
            vm_statistics64_data_t vm_stat{};
            if (host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm_stat), &count) == KERN_SUCCESS) {
                int mib[2] = { CTL_HW, HW_MEMSIZE };
                uint64_t memsize = 0;
                size_t len = sizeof(memsize);
                if (sysctl(mib, 2, &memsize, &len, nullptr, 0) == 0 && memsize > 0) {
                    m_sysStats.totalPhysMemBytes = memsize;
                    uint64_t pageSize = vm_kernel_page_size;
                    uint64_t used = (static_cast<uint64_t>(vm_stat.active_count) +
                                     static_cast<uint64_t>(vm_stat.wire_count) +
                                     static_cast<uint64_t>(vm_stat.compressor_page_count)) * pageSize;
                    if (used > memsize) used = memsize;
                    m_sysStats.usedPhysMemBytes = used;
                    m_sysStats.totalMemoryPercent = (static_cast<double>(used) / static_cast<double>(memsize)) * 100.0;
                }
            }
        }
    };

    std::unique_ptr<IProcessEngine> IProcessEngine::CreatePlatformEngine() {
        return std::make_unique<MacProcessEngine>();
    }

} // namespace ZeroCore

#endif
