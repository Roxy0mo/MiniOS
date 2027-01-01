#ifndef MINIOS_DISK_MANAGER_H
#define MINIOS_DISK_MANAGER_H

#include "../common/Types.h"
#include <list>
#include <vector>

namespace minios {

struct DiskRequest {
    int pid;
    int track;
    int queued_at = 0;  // 入队时本盘已完成的请求数。
    int arrival_tick = 0;       // 入队时的物理时钟，与已完成的请求数分开。
    static const size_t UNKNOWN_LENGTH = static_cast<size_t>(-1);
    size_t instructions_left = UNKNOWN_LENGTH; // 未提供剩余长度时沿用正常顺序。
    bool is_swap;
    int swap_page;
    bool is_write;
    bool finishing_io = false;  // 短进程的最后一笔显式读写。普通请求、换页默认不提级。

    DiskRequest(int p = -1, int t = 0, bool sw = false, int sp = -1, bool w = false)
        : pid(p), track(t), is_swap(sw), swap_page(sp), is_write(w) {}
};

class HardDisk {
public:
    static const int TOTAL_BLOCKS = 64;

    HardDisk(int disk_id, DiskSchedPolicy policy);
    ~HardDisk();

    void SubmitRequest(const DiskRequest& req);
    bool StepTick(DiskRequest& out_done);
    void RemoveProcess(int pid);

    std::vector<int> AllocateBlocks(int pid, int count);
    bool FreeBlock(int blk_id);
    void FreeAllBlocksOfProcess(int pid);

    int GetDiskId() const { return disk_id_; }
    int GetCurrentTrack() const { return current_track_; }
    long long GetTotalSeek() const { return total_seek_; }
    int GetCompletedCount() const { return completed_count_; }
    int GetQueueLength() const { return static_cast<int>(io_queue_.size()) + (IsIdle() ? 0 : 1); }
    int GetFreeBlockCount() const;
    int GetUsedBlockCount() const { return TOTAL_BLOCKS - GetFreeBlockCount(); }
    bool IsIdle() const { return active_req_.pid == -1; }

    long long EstimateReadTicks() const;
    void PrintStatus() const;

private:
    int disk_id_;
    DiskSchedPolicy policy_;
    DiskDirection direction_;
    std::list<DiskRequest> io_queue_;
    DiskRequest active_req_;
    int current_track_;
    int remaining_ticks_;
    int tick_ = 0;
    int read_ticks_;
    int write_ticks_;
    long long total_seek_;
    int completed_count_;
    static const int MAX_BYPASS = 8;  // SSTF 队首等过这么多笔请求后必须先服务。
    bool expedited_last_ = false;    // 上次破例提级后，下一次按原顺序取请求。
    std::vector<int> block_owner_;

    int ComputeServiceTicks(int from_track, const DiskRequest& req) const;
    void StartRequest(const DiskRequest& req);
    void StartNextRequest();
    void InsertSCAN(const DiskRequest& req);
    std::list<DiskRequest>::iterator PickSSD(std::list<DiskRequest>::iterator normal);
    std::list<DiskRequest>::iterator PickNextSSTF();
};

class DiskManager {
public:
    DiskManager(int num_disks, DiskSchedPolicy policy, IKernelCallbacks* callbacks);
    ~DiskManager();

    void StepDisks();

    bool RequestDiskIO(int pid, int disk_id, int track, bool is_write = false,
                       bool finishing = false, size_t instructions_left = DiskRequest::UNKNOWN_LENGTH);
    // pressure 只限制本次缺页换入。省略它时，仍按普通压力下的双盘规则选盘。
    bool RequestSwapIn(int pid, int page_no, bool is_write, bool pressure = false);

    bool AllocateBlocks(int pid, int disk_id, int count);
    bool FreeBlock(int disk_id, int blk_id);
    void RemoveProcessFromAllDisks(int pid);

    long long GetTotalSeekAllDisks() const;
    int CountUsedBlocksAllDisks() const;
    bool HasActiveDiskIO() const;
    bool IsDiskBusy(int disk_id) const;
    void PrintDiskSnapshot() const;

private:
    std::vector<HardDisk*> disks_;
    IKernelCallbacks* callbacks_;
};

} // namespace minios

#endif // MINIOS_DISK_MANAGER_H
