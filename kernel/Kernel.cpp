#include "Kernel.h"
#include "../hw_hal/hw_hal_loader.h"
#include <iostream>
#include <algorithm>

#ifndef MINIOS_IRQ_BURST_COUNT
#define MINIOS_IRQ_BURST_COUNT 4
#endif
#ifndef MINIOS_IRQ_BURST_GAP_TICKS
#define MINIOS_IRQ_BURST_GAP_TICKS 2
#endif
#ifndef MINIOS_IRQ_DYNAMIC_WINDOW
// 双盘并行时用 4 周期窗口，缩短等待下一批完成中断的时间。
#define MINIOS_IRQ_DYNAMIC_WINDOW 4
#endif
#ifndef MINIOS_IRQ_BURST_WINDOW
#define MINIOS_IRQ_BURST_WINDOW 4
#endif
#ifndef MINIOS_IRQ_QUIET_TICKS
#define MINIOS_IRQ_QUIET_TICKS 32
#endif

namespace minios {

Kernel::Kernel(const SystemConfig& cfg, bool verbose)
    : config_(cfg),
      verbose_(verbose),
      current_tick_(0),
      deadlocks_detected_(0),
      deadlocks_recovered_(0),
      skipped_instructions_(0),
      mem_stall_cycles_(0),
      irq_stall_cycles_(0),
      exec_cycles_(0),
      mem_stall_total_(0),
      irq_cycles_total_(0),
      idle_io_cycles_(0),
      proc_mgr_(NULL),
      mem_mgr_(NULL),
      dev_mgr_(NULL),
      disk_mgr_(NULL) {
    // 与 MemoryManager 的构造规则一致。例：16 KB 内存、每页 4 KB，可放 4 页。
    const unsigned int pageSize = cfg.page_size ? cfg.page_size : 4096;
    frame_count_ = cfg.ram_bytes / pageSize;
    if (frame_count_ == 0) frame_count_ = 1;

    proc_mgr_ = new ProcessManager(cfg.sched_policy, this);
    mem_mgr_  = new MemoryManager(cfg.ram_bytes, cfg.page_size, cfg.page_policy);
    dev_mgr_  = new DeviceManager(this);
    disk_mgr_ = new DiskManager(cfg.num_disks, cfg.disk_policy, this);
    if (HwHal::IsReady()) {
        HwHal::Get().mmu_reset();
        HwHal::Get().disk_reset(cfg.num_disks);
        HwHal::Get().irq_reset();
        // ASID 给快表项标记所属进程，切换进程时可以保留原来的地址映射。
        // 启动时先让单个请求及时唤醒进程，双盘并发后再由 StepTick 开启合并。
        HwHal::Get().mmu_enable_asid(1);
        HwHal::Get().irq_set_coalesce(0);
    }

}

Kernel::~Kernel() {
    delete disk_mgr_;
    delete dev_mgr_;
    delete mem_mgr_;
    delete proc_mgr_;
}

void Kernel::OnHardwareIrqCycles(int cycles) {
    if (cycles <= 0) return;
    if (!coalescing_ && MINIOS_IRQ_BURST_GAP_TICKS > 0 && MINIOS_IRQ_BURST_COUNT > 0) {
        int gap = (last_irq_tick_ >= 0) ? (current_tick_ - last_irq_tick_) : -1;
        if (gap >= 0 && gap <= MINIOS_IRQ_BURST_GAP_TICKS) {
            irq_dense_streak_++;
        } else {
            irq_dense_streak_ = 1;
        }
        if (irq_dense_streak_ >= MINIOS_IRQ_BURST_COUNT) {
            pending_irq_burst_ = true;
        }
        last_irq_tick_ = current_tick_;
    }
    irq_stall_cycles_ += cycles;
}

void Kernel::OnProcessTerminated(int pid) {
    // 系统进程退出记账与资源回收（内存、设备锁、磁盘队列）
    if (pid > 1 && HwHal::IsReady() && HwHal::Get().acct_proc_exit) {
        PCB* p = proc_mgr_ ? proc_mgr_->GetPCB(pid) : NULL;
        HwHal::Get().acct_proc_exit(pid, p ? p->GetServiceTicks() : 1);
    }
    // 终止可能发生在等待名额、磁盘传输、等待 CPU 重试中的任一阶段。
    swap_waiters_.remove_if([pid](const SwapWait& q) { return q.pid == pid; });
    admitted_swaps_.erase(pid);
    mem_mgr_->FreeProcessMemory(pid);
    dev_mgr_->ReleaseAllForProcess(pid);
    // 进程可能在多块盘上都申请过空间。每块盘都要回收它尚未主动释放的块。
    disk_mgr_->RemoveProcessFromAllDisks(pid);
    AdmitWaitingSwaps();
}

void Kernel::OnProcessBlocked(int pid, ProcessState reason) {
    if (proc_mgr_->GetRunningPid() == pid) {
        proc_mgr_->BlockCurrentProcess(reason);
    }
}

void Kernel::OnProcessWakeup(int pid, bool io_boost) {
    proc_mgr_->WakeupProcess(pid, io_boost);
}

size_t Kernel::SwapLimit() const {
    // 名额覆盖“发起换入 -> 页到达 -> 原指令访问成功”全过程。
    // 只有一两个页框时串行换入，避免两个进程还没重试就互相淘汰。
    if (frame_count_ <= 2) return 1;
    if (frame_count_ <= 4) return 2;

    // 用累计缺页率粗略判断压力。中等内存、至少一半访问缺页时收紧到两个名额。
    // 页框充裕时允许更多重叠，低缺页率时保留三个名额处理偶发的并发请求。
    if (frame_count_ <= 8) return mem_mgr_->GetFaultRate() >= 50.0 ? 2 : 3;
    return 4;
}

void Kernel::HandleFault(PCB* pcb, int page, bool write) {
    const int pid = pcb->GetPid();
    const size_t left = pcb->GetCode().size() - pcb->GetPC();
    const SwapWait request = {pid, page, write, current_tick_,
                              pcb->GetServiceTicks() <= 2 && left <= 3, left};
    // 重试再次缺页时，进程已有名额，直接重发。否则所有名额都可能在等自己释放。
    if (admitted_swaps_.count(pid) || admitted_swaps_.size() < SwapLimit()) {
        SubmitSwap(request);
    } else {
        // 阻塞后该进程不会执行下一条指令，也就不会重复进入等待队列。
        swap_waiters_.push_back(request);
        OnProcessBlocked(pid, STATE_BLOCKED_PF);
    }
}

void Kernel::SubmitSwap(const SwapWait& request) {
    admitted_swaps_.insert(request.pid);
    // 沿用 A2 的高压保护。还在内核等待的进程也要计入压力。
    const bool pressure = admitted_swaps_.size() + swap_waiters_.size() > frame_count_;
    disk_mgr_->RequestSwapIn(request.pid, request.page, request.write, pressure && !request.short_task);
}

void Kernel::AdmitWaitingSwaps() {
    // 只在名额空出来时挑选。短任务先获得换入机会，相同长度按先来先服务。
    // 队首已等 96 个物理周期，就把下一个空位留给它。这是优先条件而非完成保证。
    const int maxWait = 96;
    while (!swap_waiters_.empty() && admitted_swaps_.size() < SwapLimit()) {
        auto next = swap_waiters_.begin();
        if (current_tick_ - next->since < maxWait) {
            next = std::min_element(swap_waiters_.begin(), swap_waiters_.end(),
                [](const SwapWait& x, const SwapWait& y) { return x.instructions < y.instructions; });
        }
        const SwapWait request = *next;
        swap_waiters_.erase(next);
        SubmitSwap(request);
    }
}

void Kernel::OnSwapInComplete(int pid, int page_no, bool is_write) {
    // 只有仍在等待换页的进程才需要恢复，避免给已退出的进程重新分配页框。
    PCB* pcb = proc_mgr_->GetPCB(pid);
    if (!pcb || pcb->GetState() != STATE_BLOCKED_PF) return;

    // 磁盘传输完成后，先建立页表映射，再唤醒进程。原来的读写指令还要重试。
    // 换入完成只代表页面已经到达，进程还要排队等 CPU。这里暂不移出待重试集合。
    mem_mgr_->CompleteSwapIn(pid, page_no, is_write);
    proc_mgr_->WakeupProcess(pid, true);
}

void Kernel::LoadPrograms(const std::vector<ProgramSpec>& progs) {
    pending_programs_ = progs;
    spawned_flags_.assign(progs.size(), false);
}

void Kernel::AdmitArrivals() {
    for (size_t i = 0; i < pending_programs_.size(); ++i) {
        if (!spawned_flags_[i] && pending_programs_[i].arrival_tick <= current_tick_) {
            proc_mgr_->SpawnProgram(pending_programs_[i], current_tick_);
            spawned_flags_[i] = true;
        }
    }
}

bool Kernel::IsFinished() const {
    for (size_t i = 0; i < spawned_flags_.size(); ++i) {
        if (!spawned_flags_[i]) return false;
    }
    if (proc_mgr_->GetUserProcessCount() > 0) return false;
    if (dev_mgr_->HasActiveDevices()) return false;
    if (!swap_waiters_.empty() || !admitted_swaps_.empty()) return false;
    if (disk_mgr_->HasActiveDiskIO()) return false;
    return true;
}

void Kernel::ExecuteOneCpuCycle() {
    int pid = proc_mgr_->GetRunningPid();
    if (pid <= 1) return;
    PCB* pcb = proc_mgr_->GetPCB(pid);
    if (!pcb || pcb->GetState() != STATE_RUNNING) return;

    if (!pcb->HasMoreInstructions()) {
        proc_mgr_->ExitCurrent(current_tick_);
        return;
    }

    // 在可能引起阻塞或退出的指令之前，先把本周期记给实际执行指令的进程。
    pcb->AddServiceTick();
    const Instruction& ins = pcb->CurrentInstruction();
    switch (ins.op) {
        case OP_COMPUTE: {
            if (pcb->GetComputeLeft() < 0) {
                pcb->SetComputeLeft(ins.arg1 > 0 ? ins.arg1 : 1);
            }
            pcb->SetComputeLeft(pcb->GetComputeLeft() - 1);
            if (pcb->GetComputeLeft() <= 0) {
                pcb->AdvancePC();
            }
            break;
        }
        case OP_FORK: {
            // ForkCurrent 用父进程当前的 PC + 1 初始化子进程。父进程必须在创建后再前进。
            int child = proc_mgr_->ForkCurrent(current_tick_);
            if (child < 0) std::cerr << "[WARN] FORK failed: pid=" << pid << std::endl;
            pcb->AdvancePC();
            break;
        }
        case OP_WAIT: {
            // 有子进程尚未退出时，WaitCurrent 会阻塞父进程。
            // 子进程退出时已经完成回收并唤醒父进程，无需重复 WAIT。
            pcb->AdvancePC();
            proc_mgr_->WaitCurrent();
            break;
        }
        case OP_LOAD:
        case OP_STORE: {
            // 例如页大小为 4096 时，地址 4200 属于第 1 页。页号由内存模块计算。
            bool write = ins.op == OP_STORE;
            int page = 0;
            if (mem_mgr_->TryAccess(pid, ins.arg1, write, page)) {
                // 只有访存成功才能释放名额。换入完成时进程还可能在等待 CPU。
                if (admitted_swaps_.erase(pid)) AdmitWaitingSwaps();
                // 本周期已经执行了指令。硬件返回 5 个周期时，只需再停顿 4 个周期。
                int cycles = mem_mgr_->GetLastAccessCycles();
                if (cycles > 1) mem_stall_cycles_ += cycles - 1;
                pcb->AdvancePC();
            } else {
                // 缺页时保留 PC，页面到达并重新获得 CPU 后重试同一条指令。
                HandleFault(pcb, page, write);
            }
            break;
        }
        case OP_DEV_REQ:
        case OP_LOCK:
        case OP_UNLOCK: {
            // 设备请求和锁申请进入等待队列后，由设备模块负责完成或移交。
            // 返回 false 也可能表示正在排队。此时不能重复申请，更不能误报失败。
            pcb->AdvancePC();
            bool ok;
            if (ins.op == OP_DEV_REQ) {
                ok = dev_mgr_->RequestDevice(pid, ins.arg1, ins.arg2);
            } else if (ins.op == OP_LOCK) {
                ok = dev_mgr_->AcquireResource(pid, ins.arg1);
            } else {
                ok = dev_mgr_->ReleaseResource(pid, ins.arg1);
            }
            if (!ok && pcb->GetState() != STATE_BLOCKED_DEV) {
                std::cerr << "[WARN] Device or lock request rejected: pid=" << pid
                          << " id=" << ins.arg1 << std::endl;
            }
            break;
        }
        case OP_DISK_R:
        case OP_DISK_W: {
            // DISK_W 0 25 表示向 0 号盘的 25 号磁道写入。读写共用同一个提交接口。
            // 请求被接受后进程立即阻塞。先推进 PC，唤醒后才不会重复提交同一次读写。
            pcb->AdvancePC();
            // PC 已经前进。若短进程本次读写完成后只剩 EXIT，排队时间很可能
            // 占据它的大部分周转时间。仅给磁盘一个提示，不改变 CPU 的就绪队列。
            const bool finishing = pcb->GetServiceTicks() <= 2 && pcb->HasMoreInstructions() &&
                                   pcb->CurrentInstruction().op == OP_EXIT;
            const size_t left = pcb->GetCode().size() - pcb->GetPC();
            if (!disk_mgr_->RequestDiskIO(pid, ins.arg1, ins.arg2, ins.op == OP_DISK_W,
                                          finishing, left)) {
                std::cerr << "[WARN] Invalid disk: " << ins.arg1 << std::endl;
            }
            break;
        }
        // 两条指令共用一段处理逻辑。第一个 case 后不写 break，让申请也进入下面的代码块。
        case OP_BLK_ALLOC:
        case OP_BLK_FREE: {
            // WorkloadLoader 已把指令的两个数字依次存入 arg1 和 arg2。
            // BLK_ALLOC 0 6：在 0 号盘申请 6 个块，登记在当前进程 pid 名下。
            // BLK_FREE  0 2：释放 0 号盘上编号为 2 的一个块，这里的 2 是块号。
            // 条件运算符只执行选中的分支，ok 记录这次申请或释放是否成功。
            bool alloc = (ins.op == OP_BLK_ALLOC);
            bool ok = alloc ? disk_mgr_->AllocateBlocks(pid, ins.arg1, ins.arg2)
                            : disk_mgr_->FreeBlock(ins.arg1, ins.arg2);
            if (!ok) {
                std::cerr << "[WARN] " << (alloc ? "BLK_ALLOC" : "BLK_FREE")
                          << " failed: pid=" << pid << " disk=" << ins.arg1
                          << " arg=" << ins.arg2 << std::endl;
            }
            // 这里只更新块的归属，不发起磁盘读写，因此无需阻塞进程等待中断。
            // PC（程序计数器）指向当前指令。即使申请失败，也在告警后前进一条，
            // 否则进程可能一直重复同一个无法满足的请求。
            pcb->AdvancePC();
            break;
        }
        case OP_EXIT: {
            pcb->AdvancePC();
            proc_mgr_->ExitCurrent(current_tick_);
            break;
        }
        default: {
            skipped_instructions_++;
            // 保留未知操作码计数，便于自检查出不受支持的指令。
            pcb->AdvancePC();
            break;
        }
    }
    // 阻塞或退出可能已经让另一个进程上 CPU，不能提前扣掉它的时间片。
    if (proc_mgr_->GetRunningPid() == pid) {
        proc_mgr_->OnClockTick(current_tick_);
    } else {
        pcb->ConsumeCpuTick();
    }
}

void Kernel::CheckAndRecoverDeadlock() {
    // 设备模块返回互相等待的进程编号。例如 3 等 4、4 等 3，环中最大编号为 4。
    std::vector<int> cycle;
    if (!dev_mgr_->DetectDeadlock(cycle) || cycle.empty()) return;
    ++deadlocks_detected_;
    if (!config_.enable_deadlock_recovery) return;

    // 终止一个进程打破环路。退出回调统一释放资源，避免这里重复解锁。
    int victim = *std::max_element(cycle.begin(), cycle.end());
    if (proc_mgr_->ForceAbortProcess(victim, current_tick_)) {
        ++deadlocks_recovered_;
        if (verbose_) std::cout << "[DEADLOCK] Aborted PID=" << victim << std::endl;
    }
}

void Kernel::CheckDeadlockNow() {
    std::vector<int> cycle;
    if (dev_mgr_->DetectDeadlock(cycle)) {
        std::cout << "[DEADLOCK] Cycle detected.\n";
    } else {
        std::cout << "[DEADLOCK] No deadlock.\n";
    }
}

void Kernel::StepTick() {
    AdmitArrivals();
    // 双盘并行或单盘连续出现密集中断时开启合并。连续空闲一段时间后再关闭，
    // 避免一次短暂的队列空隙触发两次昂贵的窗口重配。
    if (HwHal::IsReady() && HwHal::Get().irq_set_coalesce_ex) {
        const int quietTicks = MINIOS_IRQ_QUIET_TICKS;
        bool busy = disk_mgr_->HasActiveDiskIO();
        if (busy) last_disk_tick_ = current_tick_;
        bool both_disks_busy = disk_mgr_->IsDiskBusy(0) && disk_mgr_->IsDiskBusy(1);
        const int window = both_disks_busy ? MINIOS_IRQ_DYNAMIC_WINDOW : MINIOS_IRQ_BURST_WINDOW;
        bool enable = both_disks_busy || pending_irq_burst_;
        pending_irq_burst_ = false;
        if ((!coalescing_ && enable) ||
            (coalescing_ && current_tick_ - last_disk_tick_ >= quietTicks)) {
            coalescing_ = !coalescing_;
            int cost = HwHal::Get().irq_set_coalesce_ex(coalescing_ ? window : 0, current_tick_);
            if (cost > 0) irq_stall_cycles_ += cost;
        }
    }

    disk_mgr_->StepDisks();
    // 两块盘都完成本轮计时后再补交请求，新请求从下一拍开始计时。
    AdmitWaitingSwaps();
    dev_mgr_->StepDevices();

    // 统一物理时钟推进：APIC 中断抢占 > TLB/DRAM 访存停顿 > 有效指令执行 > I/O 等待空闲
    if (irq_stall_cycles_ > 0) {
        irq_stall_cycles_--;
        irq_cycles_total_++;
    } else if (mem_stall_cycles_ > 0) {
        mem_stall_cycles_--;
        mem_stall_total_++;
        if (proc_mgr_->GetRunningPid() > 1) {
            proc_mgr_->OnClockTick(current_tick_);
        }
    } else {
        if (proc_mgr_->GetRunningPid() > 1) {
            exec_cycles_++;
            ExecuteOneCpuCycle();
        } else {
            idle_io_cycles_++;
        }
    }

    if ((proc_mgr_->GetRunningPid() == 1 && proc_mgr_->GetUserProcessCount() > 0 &&
         !disk_mgr_->HasActiveDiskIO() && !dev_mgr_->HasActiveDevices() &&
         irq_stall_cycles_ == 0 && mem_stall_cycles_ == 0) ||
        (current_tick_ > 0 && current_tick_ % 16 == 0)) {
        CheckAndRecoverDeadlock();
    }

    if (HwHal::IsReady() && HwHal::Get().on_tick) {
        HwHal::Get().on_tick(current_tick_, disk_mgr_->IsDiskBusy(1) ? 1 : 0);
    }
    current_tick_++;
}

BenchmarkMetrics Kernel::RunToCompletion(int max_ticks) {
    while (!IsFinished() && current_tick_ < max_ticks) {
        StepTick();
    }
    return CollectMetrics();
}

BenchmarkMetrics Kernel::CollectMetrics() const {
    BenchmarkMetrics m;
    m.total_ticks         = current_tick_;
    m.completed_procs     = proc_mgr_->GetCompletedCount();
    m.avg_turnaround      = proc_mgr_->GetAverageTurnaround();
    m.max_weighted_turnaround = proc_mgr_->GetMaxWeightedTurnaround();
    m.mem_accesses        = mem_mgr_->GetAccessCount();
    m.page_faults         = mem_mgr_->GetPageFaultCount();
    m.fault_rate_pct      = mem_mgr_->GetFaultRate();
    m.swap_outs           = mem_mgr_->GetSwapOutCount();
    m.swap_ins            = mem_mgr_->GetSwapInCount();
    m.total_disk_seek     = disk_mgr_->GetTotalSeekAllDisks();
    m.deadlocks_detected  = deadlocks_detected_;
    m.deadlocks_recovered = deadlocks_recovered_;
    m.leaked_frames       = mem_mgr_->CountUsedFrames();
    m.leaked_locks        = dev_mgr_->CountHeldLocks();
    m.leaked_disk_blocks  = disk_mgr_->CountUsedBlocksAllDisks();
    m.skipped_instructions = skipped_instructions_;
    m.exec_cycles = exec_cycles_;
    m.mem_stall_cycles = mem_stall_total_;
    m.irq_cycles = irq_cycles_total_;
    m.idle_io_cycles = idle_io_cycles_;
    if (HwHal::IsReady()) {
        HwMmuStats ms; HwHal::Get().mmu_get_stats(&ms);
        m.tlb_hits = ms.tlb_hits; m.tlb_misses = ms.tlb_misses;
        long long ttot = ms.tlb_hits + ms.tlb_misses;
        m.tlb_miss_rate_pct = (ttot > 0) ? (100.0 * ms.tlb_misses / ttot) : 0.0;
        m.dram_row_conflicts = ms.dram_row_conflicts;
        m.hw_mem_cycles = ms.total_mem_cycles;
        long long dio = 0, gc = 0, th = 0;
        for (int d = 0; d < config_.num_disks; ++d) {
            HwDiskStats ds; HwHal::Get().disk_get_stats(d, &ds);
            dio += ds.total_io_cycles; gc += ds.total_gc_stalls; th += ds.total_thermal_throttles;
        }
        m.hw_disk_io_cycles = dio; m.hw_ssd_gc_stalls = gc; m.hw_thermal_throttles = th;
        HwIrqStats is; HwHal::Get().irq_get_stats(&is);
        m.irq_overhead_cycles = is.total_irq_overhead_cycles;
        m.irq_coalesced = is.total_irqs_coalesced;
        m.irq_reconf_cycles = is.total_reconf_cycles;
    }
    return m;
}

} // namespace minios
