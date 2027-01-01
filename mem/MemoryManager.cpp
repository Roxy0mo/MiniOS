#include "MemoryManager.h"
#include "../hw_hal/hw_hal_loader.h"
#include <iostream>
#include <iomanip>

namespace minios {

MemoryManager::MemoryManager(unsigned int ram_bytes, unsigned int page_size, PageReplPolicy policy)
    : ram_bytes_(ram_bytes),
      page_size_(page_size > 0 ? page_size : 4096),
      num_frames_(ram_bytes / (page_size > 0 ? page_size : 4096)),
      policy_(policy),
      access_seq_(0),
      clock_hand_(0),
      total_accesses_(0),
      page_faults_(0),
      swap_outs_(0),
      swap_ins_(0),
      last_access_cycles_(0) {
    if (num_frames_ == 0) num_frames_ = 1;
    frames_.resize(num_frames_);
}

MemoryManager::~MemoryManager() {}

int MemoryManager::FindFreeFrame() const {
    for (unsigned int i = 0; i < num_frames_; ++i) {
        if (frames_[i].IsFree()) return static_cast<int>(i);
    }
    return -1;
}

int MemoryManager::SelectVictimLRU(int skip) const {
    int victim = -1;
    for (unsigned int i = 0; i < num_frames_; ++i) {
        const FrameEntry& f = frames_[i];
        if (static_cast<int>(i) == skip || f.pinned || f.IsFree()) continue;
        if (victim < 0 || f.last_access_seq < frames_[victim].last_access_seq)
            victim = static_cast<int>(i);
    }
    return victim;
}

int MemoryManager::SelectVictimClock(int skip) {
    // 每轮先找未访问的干净页，再找未访问的脏页。第二遍给访问过的页一次机会。
    // 两轮后所有可淘汰页都已检查；全部被固定时返回 -1，避免死循环。
    for (int pass = 0; pass < 4; ++pass) {
        const bool dirty_pass = (pass % 2 != 0);
        for (unsigned int i = 0; i < num_frames_; ++i) {
            const unsigned int index = clock_hand_;
            clock_hand_ = (clock_hand_ + 1) % num_frames_;
            FrameEntry& f = frames_[index];
            if (static_cast<int>(index) == skip || f.pinned || f.IsFree()) continue;
            if (!f.referenced && f.dirty == dirty_pass) return static_cast<int>(index);
            if (dirty_pass && f.referenced) {
                f.referenced = false;
                page_tables_[f.pid][f.page_no].referenced = false;
            }
        }
    }
    return -1;
}

void MemoryManager::EvictFrame(int frame_id) {
    if (frame_id < 0 || static_cast<unsigned int>(frame_id) >= num_frames_) return;
    FrameEntry& f = frames_[frame_id];
    if (f.pid > 0) {
        PageTableEntry& pte = page_tables_[f.pid][f.page_no];
        if (f.dirty || pte.dirty) {
            // 模拟器用交换区标记和计数表示写回，不额外阻塞被淘汰页的进程。
            swap_outs_++;
            pte.in_swap = true;
            pte.dirty = false;
        }
        pte.referenced = false;
        pte.valid = false;
        pte.frame_id = -1;
    }
    f.Clear();
}

bool MemoryManager::TryAccess(int pid, unsigned int vaddr, bool is_write, int& out_page_no) {
    out_page_no = static_cast<int>(vaddr / page_size_);
    ++total_accesses_;
    ++access_seq_;
    last_access_cycles_ = 0;
    PageTableEntry& pte = page_tables_[pid][out_page_no];
    if (!pte.valid) {
        ++page_faults_;
        return false;
    }

    FrameEntry& frame = frames_[pte.frame_id];
    frame.retryChance = false;
    frame.referenced = pte.referenced = true;
    frame.dirty = pte.dirty = pte.dirty || is_write;
    frame.last_access_seq = pte.last_access_seq = access_seq_;
    if (HwHal::IsReady() && HwHal::Get().mmu_access) {
        last_access_cycles_ = HwHal::Get().mmu_access(pid, out_page_no, pte.frame_id, is_write);
    }
    return true;
}

void MemoryManager::CompleteSwapIn(int pid, int page_no, bool is_write) {
    // 只完成仍有页表项的缺页请求，忽略退出后的迟到回调和重复完成。
    auto table = page_tables_.find(pid);
    if (table == page_tables_.end()) return;
    auto entry = table->second.find(page_no);
    if (entry == table->second.end() || entry->second.valid) return;

    int id = FindFreeFrame();
    if (id < 0) {
        const auto pick = [this](int skip) {
            return policy_ == REPL_LRU ? SelectVictimLRU(skip) : SelectVictimClock(skip);
        };
        id = pick(-1);
        if (id < 0) return;
        // 只给首选页一次让位机会；无备选时仍淘汰它，单帧也能继续。
        if (frames_[id].retryChance) {
            frames_[id].retryChance = false;
            const int alt = pick(id);
            if (alt >= 0) id = alt;
        }
        EvictFrame(id);
    }
    PageTableEntry& pte = entry->second;
    FrameEntry& frame = frames_[id];
    frame.pid = pid;
    frame.page_no = page_no;
    pte.frame_id = id;
    pte.valid = true;
    pte.in_swap = false;
    frame.referenced = pte.referenced = true;
    frame.dirty = pte.dirty = is_write;
    frame.last_access_seq = pte.last_access_seq = ++access_seq_;
    frame.retryChance = true;
    ++swap_ins_;
}

void MemoryManager::FreeProcessMemory(int pid) {
    for (FrameEntry& frame : frames_) {
        if (frame.pid == pid) frame.Clear();
    }
    page_tables_.erase(pid);
}

double MemoryManager::GetFaultRate() const {
    if (total_accesses_ == 0) return 0.0;
    return (100.0 * static_cast<double>(page_faults_)) / static_cast<double>(total_accesses_);
}

int MemoryManager::CountUsedFrames() const {
    int cnt = 0;
    for (unsigned int i = 0; i < num_frames_; ++i) {
        if (!frames_[i].IsFree()) cnt++;
    }
    return cnt;
}

void MemoryManager::PrintMemorySnapshot() const {
    std::cout << "=== Memory Frames (" << CountUsedFrames() << "/" << num_frames_
              << " used, Faults=" << page_faults_ << "/" << total_accesses_ << ") ===\n";
    for (unsigned int i = 0; i < num_frames_; ++i) {
        const FrameEntry& f = frames_[i];
        std::cout << "  Frame[" << i << "] PID=" << f.pid << " Page=" << f.page_no
                  << " R=" << f.referenced << " D=" << f.dirty << "\n";
    }
}

} // namespace minios
