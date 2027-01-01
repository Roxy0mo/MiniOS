#ifndef MINIOS_DEVICE_MANAGER_H
#define MINIOS_DEVICE_MANAGER_H

#include "../common/Types.h"
#include <list>
#include <map>
#include <string>
#include <vector>

namespace minios {

struct DeviceJob {
    int pid;
    int duration;
    DeviceJob(int p = -1, int d = 1) : pid(p), duration(d < 1 ? 1 : d) {}
};

struct DeviceControlBlock {
    int dev_id;
    std::string name;
    DeviceType type;
    int active_pid;               // -1 if idle
    int remaining_ticks;          // Hardware timer for active job
    int spool_capacity;           // >0 for DEV_SPOOLING
    std::list<DeviceJob> spool_buffer;
    std::list<DeviceJob> wait_queue;

    DeviceControlBlock()
        : dev_id(0), name(""), type(DEV_EXCLUSIVE),
          active_pid(-1), remaining_ticks(0), spool_capacity(0) {}
};

struct ResourceLock {
    int res_id;
    int holder_pid;               // -1 if free
    std::list<int> wait_queue;

    ResourceLock() : res_id(0), holder_pid(-1) {}
};

// Completion-driven APIC interrupt coalescing policy. One instance per Kernel.
class IrqWindowPolicy {
public:
    IrqWindowPolicy()
        : window_(0),
          burst_count_(0),
          last_completion_tick_(-1),
          last_busy_tick_(-1),
          open_pending_(false) {}

    // Call once before DiskManager::StepDisks(). Returns the target window.
    int decide(int tick, bool busy) {
        if (busy) last_busy_tick_ = tick;

        int target_window = window_;
        if (window_ != 0 && last_busy_tick_ >= 0 &&
            tick - last_busy_tick_ >= QUIET_TICKS) {
            target_window = 0;
        }
        if (window_ == 0 && busy && open_pending_) {
            target_window = OPEN_WINDOW;
        }

        open_pending_ = false;
        if (target_window != window_) {
            window_ = target_window;
            ClearBurstState();
        }
        return window_;
    }

    // Call once after DiskManager::StepDisks() with the completions seen there.
    void observe(int tick, int completions) {
        if (window_ != 0 || completions <= 0) return;

        for (int i = 0; i < completions; ++i) {
            int gap = tick - last_completion_tick_;
            if (last_completion_tick_ >= 0 && gap >= 0 && gap <= BURST_GAP_TICKS) {
                ++burst_count_;
            } else {
                burst_count_ = 1;
            }
            last_completion_tick_ = tick;
            if (burst_count_ >= BURST_COUNT) {
                open_pending_ = true;
            }
        }
    }

private:
    enum {
        OPEN_WINDOW = 4,
        QUIET_TICKS = 32,
        BURST_COUNT = 4,
        BURST_GAP_TICKS = 2
    };

    int window_;
    int burst_count_;
    int last_completion_tick_;
    int last_busy_tick_;
    bool open_pending_;

    void ClearBurstState() {
        burst_count_ = 0;
        last_completion_tick_ = -1;
    }
};

class DeviceManager {
public:
    static const int MAX_RESOURCES = 8;

    explicit DeviceManager(IKernelCallbacks* callbacks);
    ~DeviceManager();

    // Advance all busy device hardware timers by 1 tick; fires wakeup interrupts on completion
    void StepDevices();

    bool RequestDevice(int pid, int dev_id, int duration);
    bool AcquireResource(int pid, int res_id);
    bool ReleaseResource(int pid, int res_id);
    bool DetectDeadlock(std::vector<int>& cycle_out) const;
    void ReleaseAllForProcess(int pid);

    int CountHeldLocks() const;
    bool HasActiveDevices() const;
    void PrintDeviceSnapshot() const;

private:
    IKernelCallbacks* callbacks_;
    std::vector<DeviceControlBlock> devices_;
    std::vector<ResourceLock> resources_;

    void StartNextJob(DeviceControlBlock& device);
    void PromoteSpoolWaiters(DeviceControlBlock& device);

    bool DfsDetectCycle(int node,
                        const std::map<int, std::vector<int> >& adj,
                        std::map<int, int>& color,
                        std::vector<int>& path,
                        std::vector<int>& cycle_out) const;
};

} // namespace minios

#endif // MINIOS_DEVICE_MANAGER_H
