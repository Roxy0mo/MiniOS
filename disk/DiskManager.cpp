#include "DiskManager.h"
#include "../hw_hal/hw_hal_loader.h"
#include <iostream>
#include <cstdlib>
#include <climits>
#include <algorithm>
#include <iterator>

namespace minios {

HardDisk::HardDisk(int disk_id, DiskSchedPolicy policy)
    : disk_id_(disk_id),
      policy_(policy),
      direction_(DIR_INC),
      active_req_(-1, 0, false, -1, false),
      current_track_(0),
      remaining_ticks_(0),
      read_ticks_(disk_id == 1 ? 2 : 5),
      write_ticks_(disk_id == 1 ? 2 : 5),
      total_seek_(0),
      completed_count_(0),
      block_owner_(TOTAL_BLOCKS, 0) {}

HardDisk::~HardDisk() {}

int HardDisk::ComputeServiceTicks(int from_track, const DiskRequest& req) const {
    if (HwHal::IsReady()) {
        int is_write = req.is_write ? 1 : 0;
        int qd = static_cast<int>(io_queue_.size()) + 1;
        return HwHal::Get().disk_calc_service_cycles(disk_id_, from_track, req.track, is_write, qd);
    }
    int dist = std::abs(req.track - from_track);
    int t = 1 + (dist / 25);
    return (t < 1) ? 1 : t;
}

void HardDisk::StartRequest(const DiskRequest& req) {
    int old_track = current_track_;
    int dist = std::abs(req.track - old_track);
    total_seek_ += dist;
    if (req.track > old_track) direction_ = DIR_INC;
    else if (req.track < old_track) direction_ = DIR_DEC;
    current_track_ = req.track;
    active_req_ = req;
    remaining_ticks_ = ComputeServiceTicks(old_track, req);
    // 只使用这一次真实的硬件返回值。读写分别做指数平均，避免把慢写当成读耗时。
    int& estimate = req.is_write ? write_ticks_ : read_ticks_;
    estimate = (estimate + remaining_ticks_ + 1) / 2;  // 新旧各一半，向上取整。
}

long long HardDisk::EstimateReadTicks() const {
    // 若再加一笔读，预计耗时 = 当前剩余时间 + 队列工作量 + 这笔读本身。
    // 未来的插队、寻道和热节流不可预知，所以估算只用于选盘，不用于计时。
    long long total = remaining_ticks_ + read_ticks_;
    for (const DiskRequest& req : io_queue_) {
        total += req.is_write ? write_ticks_ : read_ticks_;
    }
    return total;
}

void HardDisk::InsertSCAN(const DiskRequest& req) {
    // 按磁头经过请求的先后顺序排队。磁头在 50 且向上时，先到 60、80，再折返到 40、20。
    // 这里用 LOOK 的折返规则：当前方向没有请求时就折返，不额外访问空磁道。
    const bool up = direction_ == DIR_INC;
    const bool ahead = up ? req.track >= current_track_ : req.track <= current_track_;
    auto it = io_queue_.begin();
    for (; it != io_queue_.end(); ++it) {
        bool otherAhead = up ? it->track >= current_track_ : it->track <= current_track_;
        if (ahead != otherAhead) {
            if (ahead) break;  // 去程请求排在回程请求之前
            continue;
        }
        // 同一段路上，向上时小磁道优先，向下时大磁道优先。相同磁道按到达顺序。
        bool ascending = ahead ? up : !up;
        if (ascending && req.track < it->track) break;
        if (!ascending && req.track > it->track) break;
    }
    // SSD 可能在扫描途中提早处理短请求，磁头方向因此改变。
    // 新请求不能越过已经排在同一磁道的读写，即便插入点因转向而提前。
    if (disk_id_ == 1 && policy_ == DISK_SCAN) {
        for (auto older = it; older != io_queue_.end(); ++older) {
            if (older->track == req.track) it = std::next(older);
        }
    }
    io_queue_.insert(it, req);
}

std::list<DiskRequest>::iterator HardDisk::PickNextSSTF() {
    // SSTF 每次选离当前磁头最近的请求。距离相同时保留先到的请求。
    auto best = io_queue_.begin();
    // SSTF 按到达顺序保存等待队列。若队首已经等过 8 次完成事件，
    // 就让它先执行，避免近磁道请求不断插队。这里数的是请求，不是时钟周期。
    if (completed_count_ - best->queued_at >= MAX_BYPASS) return best;
    for (auto it = io_queue_.begin(); it != io_queue_.end(); ++it) {
        if (std::abs(it->track - current_track_) < std::abs(best->track - current_track_)) {
            best = it;
        }
    }
    return best;
}

std::list<DiskRequest>::iterator HardDisk::PickSSD(std::list<DiskRequest>::iterator normal) {
    // SSD 上先看等待时间。老请求超过阈值时，下一次选盘内请求就优先服务它。
    const int maxWait = 96;
    auto oldest = std::min_element(io_queue_.begin(), io_queue_.end(),
        [](const DiskRequest& x, const DiskRequest& y) { return x.arrival_tick < y.arrival_tick; });
    if (tick_ - oldest->arrival_tick >= maxWait) return oldest;
    if (expedited_last_ || normal->finishing_io) return normal;

    // 只在相同读写类型中给剩余指令少的进程一次优先机会。
    // 最后只剩 EXIT 的短作业排在最前面。不把换页请求当作短进程的收尾指令。
    auto best = normal;
    size_t fewest = normal->instructions_left;
    for (auto it = io_queue_.begin(); it != io_queue_.end(); ++it) {
        if (it->is_swap || it->is_write != normal->is_write) continue;
        const size_t left = it->finishing_io ? 0 : it->instructions_left;
        if (left >= fewest) continue;
        const bool blocked = std::any_of(io_queue_.begin(), it,
            [it](const DiskRequest& earlier) { return earlier.track == it->track; });
        if (!blocked) {
            best = it;
            fewest = left;
        }
    }
    return best;
}

void HardDisk::StartNextRequest() {
    if (io_queue_.empty()) {
        expedited_last_ = false;
        return;
    }

    // 先按原策略选出下一笔。机械盘扫描要保持磁头方向，FCFS 必须先来先服务。
    // 只在最短寻道优先（SSTF）或固态盘的扫描队列中考虑短请求。
    auto normal = policy_ == DISK_SSTF ? PickNextSSTF() : io_queue_.begin();
    auto next = normal;
    const bool ssd = disk_id_ == 1 && (policy_ == DISK_SCAN || policy_ == DISK_SSTF);
    const bool waitedTooLong = policy_ == DISK_SSTF &&
                               completed_count_ - normal->queued_at >= MAX_BYPASS;
    if (ssd && !waitedTooLong) {
        next = PickSSD(normal);
    } else if (policy_ == DISK_SSTF && !expedited_last_ && !waitedTooLong && !normal->finishing_io) {
        for (auto it = io_queue_.begin(); it != io_queue_.end(); ++it) {
            // 读只替换读，写只替换写。不能为了提速把 SSD 的写请求改成读请求。
            if (!it->finishing_io || it->is_write != normal->is_write) continue;

            // 同一磁道若还有更早的请求，保持原顺序。这里只检查第一个合适的候选。
            const bool sameTrackAhead = std::any_of(io_queue_.begin(), it,
                [it](const DiskRequest& other) { return other.track == it->track; });
            if (!sameTrackAhead) next = it;
            break;
        }
    }
    // 普通短请求不能连续插队。超时保护和 SSTF 队首保护优先。
    expedited_last_ = next != normal;
    DiskRequest request = *next;
    io_queue_.erase(next);  // 硬件计算队列深度时会把正在服务的请求单独加一。
    StartRequest(request);
}

void HardDisk::SubmitRequest(const DiskRequest& req) {
    if (IsIdle()) {
        StartRequest(req);
    } else {
        DiskRequest waiting = req;
        waiting.arrival_tick = tick_;
        waiting.queued_at = completed_count_;
        if (policy_ == DISK_SCAN || policy_ == DISK_LOOK) {
            InsertSCAN(waiting);
        } else {
            io_queue_.push_back(waiting);
        }
    }
}

bool HardDisk::StepTick(DiskRequest& out_done) {
    ++tick_;  // 每次 StepTick 都是一拍，空闲时也要前进。
    if (IsIdle()) return false;
    remaining_ticks_--;
    if (remaining_ticks_ > 0) return false;

    out_done = active_req_;
    completed_count_++;
    active_req_ = DiskRequest(-1, 0, false, -1, false);

    StartNextRequest();
    return true;
}

void HardDisk::RemoveProcess(int pid) {
    for (std::list<DiskRequest>::iterator it = io_queue_.begin(); it != io_queue_.end(); ) {
        if (it->pid == pid) it = io_queue_.erase(it);
        else ++it;
    }
    if (active_req_.pid == pid) {
        active_req_ = DiskRequest(-1, 0, false, -1, false);
        remaining_ticks_ = 0;
        // 被取消的请求不会产生完成中断。立即接手下一项，避免其他进程一直等待。
        StartNextRequest();
    }
    FreeAllBlocksOfProcess(pid);
}

// 为进程 pid 申请 count 个块。成功返回实际分到的块号列表，失败返回空列表。
// block_owner_[i] 的下标 i 是块号，值是占用者的进程编号（PID）。值为 0 表示空闲。
std::vector<int> HardDisk::AllocateBlocks(int pid, int count) {
    std::vector<int> allocated;
    // 先确认能一次分够，再修改归属表。例如只剩 59 块却申请 60 块时，
    // 直接返回空列表，原来的 59 块仍然可用，也就不需要撤销部分分配。
    if (pid <= 0 || count <= 0 || count > GetFreeBlockCount()) return allocated;

    // 从小到大找空闲块，允许块号不连续。例如 1 号块已占用时，可以分到 0、2、3。
    // 每找到一个空闲块，就登记归属、保存块号，并将还需要的块数 count 减一。
    for (int i = 0; i < TOTAL_BLOCKS && count > 0; ++i) {
        if (block_owner_[i] == 0) {
            block_owner_[i] = pid;
            allocated.push_back(i);
            --count;
        }
    }
    return allocated;
}

// 释放单个块。接口只传入块号，因此这里只检查范围和占用状态，不校验调用者身份。
bool HardDisk::FreeBlock(int blk_id) {
    // 每盘有 64 个块，合法下标为 0 到 63。先检查边界，才能安全访问数组。
    if (blk_id < 0 || blk_id >= TOTAL_BLOCKS) return false;
    // 已经空闲说明没有块可释放，例如连续两次释放同一个块。
    if (block_owner_[blk_id] == 0) return false;
    block_owner_[blk_id] = 0;
    return true;
}

// 进程退出时按 PID 扫描本盘。已释放的块和其他进程的块都保持原样。
void HardDisk::FreeAllBlocksOfProcess(int pid) {
    for (int i = 0; i < TOTAL_BLOCKS; ++i) {
        if (block_owner_[i] == pid) block_owner_[i] = 0;
    }
}

int HardDisk::GetFreeBlockCount() const {
    int cnt = 0;
    for (int i = 0; i < TOTAL_BLOCKS; ++i) {
        if (block_owner_[i] == 0) cnt++;
    }
    return cnt;
}

void HardDisk::PrintStatus() const {
    std::cout << "[DISK#" << disk_id_ << "] Head=" << current_track_
              << " TotalSeek=" << total_seek_
              << " Done=" << completed_count_
              << " Queue=" << io_queue_.size()
              << " FreeBlks=" << GetFreeBlockCount() << "/" << TOTAL_BLOCKS << std::endl;
}

// ==================== DiskManager ====================

DiskManager::DiskManager(int num_disks, DiskSchedPolicy policy, IKernelCallbacks* callbacks)
    : callbacks_(callbacks) {
    if (num_disks < 1) num_disks = 1;
    for (int i = 0; i < num_disks; ++i) {
        disks_.push_back(new HardDisk(i, policy));
    }
}

DiskManager::~DiskManager() {
    for (size_t i = 0; i < disks_.size(); ++i) delete disks_[i];
    disks_.clear();
}

void DiskManager::StepDisks() {
    int now_tick = callbacks_ ? callbacks_->GetCurrentTick() : 0;
    for (size_t i = 0; i < disks_.size(); ++i) {
        DiskRequest done;
        if (disks_[i]->StepTick(done)) {
            if (HwHal::IsReady()) {
                int irq_c = HwHal::Get().irq_on_io_complete(now_tick);
                if (irq_c > 0 && callbacks_) callbacks_->OnHardwareIrqCycles(irq_c);
            }
            if (done.is_swap) {
                if (callbacks_) callbacks_->OnSwapInComplete(done.pid, done.swap_page, done.is_write);
            } else {
                if (callbacks_) callbacks_->OnProcessWakeup(done.pid, true);
            }
        }
    }
}

bool DiskManager::RequestDiskIO(int pid, int disk_id, int track, bool is_write, bool finishing,
                                size_t instructions_left) {
    if (disk_id < 0 || disk_id >= static_cast<int>(disks_.size())) return false;
    DiskRequest request(pid, track, false, -1, is_write);
    request.finishing_io = finishing;
    request.instructions_left = instructions_left;
    disks_[disk_id]->SubmitRequest(request);
    if (callbacks_) callbacks_->OnProcessBlocked(pid, STATE_BLOCKED_IO);
    return true;
}

bool DiskManager::RequestSwapIn(int pid, int page_no, bool is_write, bool pressure) {
    if (disks_.empty()) return false;
    // 保留原有换页磁道映射。普通 DISK_R 和 DISK_W 仍使用指令指定的盘号。
    int swap_track = 150 + ((pid * 7 + page_no * 5) % 48);

    // 只有读缺页可以选盘。显式 DISK_R、DISK_W 仍按指令中的盘号执行。
    bool offload = false;
    if (!pressure && !is_write && disks_.size() > 1 && !disks_[0]->IsIdle()) {
        const HardDisk& hdd = *disks_[0];
        const HardDisk& ssd = *disks_[1];
        // 固态盘空闲时沿用原来的并行分流。双盘都忙时，机械盘至少还排着一笔
        // 才考虑切换，避免为了很小的预计收益干扰正在工作的另一块盘。
        offload = ssd.IsIdle() || (hdd.GetQueueLength() >= 2 &&
                                   ssd.EstimateReadTicks() < hdd.EstimateReadTicks());
    }
    const int target = offload ? 1 : 0;
    disks_[target]->SubmitRequest(DiskRequest(pid, swap_track, true, page_no, is_write));
    if (callbacks_) callbacks_->OnProcessBlocked(pid, STATE_BLOCKED_PF);
    return true;
}

// DiskManager 负责选盘，HardDisk 负责管理一块盘内的空间。
// 内核只关心操作是否成功，所以用 !empty() 将非空块号列表转换为 true。
bool DiskManager::AllocateBlocks(int pid, int disk_id, int count) {
    if (disk_id < 0 || disk_id >= static_cast<int>(disks_.size())) return false;
    return !disks_[disk_id]->AllocateBlocks(pid, count).empty();
}

bool DiskManager::FreeBlock(int disk_id, int blk_id) {
    if (disk_id < 0 || disk_id >= static_cast<int>(disks_.size())) return false;
    return disks_[disk_id]->FreeBlock(blk_id);
}

void DiskManager::RemoveProcessFromAllDisks(int pid) {
    for (size_t i = 0; i < disks_.size(); ++i) disks_[i]->RemoveProcess(pid);
}

long long DiskManager::GetTotalSeekAllDisks() const {
    long long s = 0;
    for (size_t i = 0; i < disks_.size(); ++i) s += disks_[i]->GetTotalSeek();
    return s;
}

int DiskManager::CountUsedBlocksAllDisks() const {
    int used = 0;
    for (size_t i = 0; i < disks_.size(); ++i) used += disks_[i]->GetUsedBlockCount();
    return used;
}

bool DiskManager::IsDiskBusy(int disk_id) const {
    if (disk_id < 0 || disk_id >= static_cast<int>(disks_.size())) return false;
    return !disks_[disk_id]->IsIdle();
}

bool DiskManager::HasActiveDiskIO() const {
    for (size_t i = 0; i < disks_.size(); ++i) {
        if (!disks_[i]->IsIdle()) return true;
    }
    return false;
}

void DiskManager::PrintDiskSnapshot() const {
    for (size_t i = 0; i < disks_.size(); ++i) disks_[i]->PrintStatus();
}

} // namespace minios
