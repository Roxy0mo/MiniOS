#ifndef MINIOS_KERNEL_H
#define MINIOS_KERNEL_H

#include "../common/Types.h"
#include "../proc/ProcessManager.h"
#include "../mem/MemoryManager.h"
#include "../dev/DeviceManager.h"
#include "../disk/DiskManager.h"
#include "WorkloadLoader.h"
#include <string>
#include <list>
#include <set>
#include <vector>

namespace minios {

class Kernel : public IKernelCallbacks {
public:
    explicit Kernel(const SystemConfig& cfg, bool verbose = false);
    ~Kernel();

    // IKernelCallbacks
    virtual void OnProcessTerminated(int pid);
    virtual void OnProcessBlocked(int pid, ProcessState reason);
    virtual void OnProcessWakeup(int pid, bool io_boost);
    virtual void OnSwapInComplete(int pid, int page_no, bool is_write);
    virtual int GetCurrentTick() const { return current_tick_; }
    virtual void OnHardwareIrqCycles(int cycles);

    void LoadPrograms(const std::vector<ProgramSpec>& progs);
    bool IsFinished() const;

    // Advance virtual hardware + CPU + Interrupts by 1 tick
    void StepTick();
    BenchmarkMetrics RunToCompletion(int max_ticks = 20000);
    BenchmarkMetrics CollectMetrics() const;

    void ShowProcess() const { proc_mgr_->PrintProcessSnapshot(current_tick_); }
    void ShowMemory()  const { mem_mgr_->PrintMemorySnapshot(); }
    void ShowDevice()  const { dev_mgr_->PrintDeviceSnapshot(); }
    void ShowDisk()    const { disk_mgr_->PrintDiskSnapshot(); }
    void CheckDeadlockNow();

private:
    SystemConfig config_;
    bool verbose_;
    int current_tick_;

    struct SwapWait {
        int pid;
        int page;
        bool write;
        int since;           // 缺页时的物理时钟，用于防止长请求一直等。
        bool short_task;
        size_t instructions; // 含当前指令。只估计剩余工作量，不读取后面的指令内容。
    };
    unsigned int frame_count_;
    std::list<SwapWait> swap_waiters_;  // 缺页后还没向硬盘提交的进程，按到达顺序保存。
    std::set<int> admitted_swaps_;      // 已提交，或者页面已到但原指令还没重试成功。

    size_t SwapLimit() const;
    void HandleFault(PCB* pcb, int page, bool write);
    void SubmitSwap(const SwapWait& request);
    void AdmitWaitingSwaps();

    int last_disk_tick_ = 0;
    int last_irq_tick_ = -1000000;
    int irq_dense_streak_ = 0;
    bool pending_irq_burst_ = false;
    bool coalescing_ = false;
    int deadlocks_detected_;
    int deadlocks_recovered_;
    int skipped_instructions_;
    int mem_stall_cycles_;
    int irq_stall_cycles_;
    long long exec_cycles_;
    long long mem_stall_total_;
    long long irq_cycles_total_;
    long long idle_io_cycles_;

    std::vector<ProgramSpec> pending_programs_;
    std::vector<bool> spawned_flags_;

    ProcessManager* proc_mgr_;
    MemoryManager* mem_mgr_;
    DeviceManager* dev_mgr_;
    DiskManager* disk_mgr_;

    void AdmitArrivals();
    void ExecuteOneCpuCycle();
    void CheckAndRecoverDeadlock();
};

} // namespace minios

#endif // MINIOS_KERNEL_H
