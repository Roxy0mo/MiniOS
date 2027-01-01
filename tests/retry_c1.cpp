// Standalone white-box probe. Compile as one TU with /I<tree>, not with other objects.
#include <cstdlib>
#include <iostream>
#include <map>
#include <vector>
#include "common/Types.h"
// Restrict access change to the class under test; no changes to production files.
#define private public
#include "mem/MemoryManager.h"
#undef private
#include "mem/MemoryManager.cpp"

using namespace minios;
static const unsigned P = 4096;
static int checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::exit(1); } } while (0)

static bool accessPage(MemoryManager& m, int pid, int page = 0, bool store = false) {
    int actual = -1;
    bool hit = m.TryAccess(pid, page * P + 3, store, actual);
    CHECK(actual == page);
    return hit;
}
static void arrive(MemoryManager& m, int pid, bool store = false) {
    int n = m.GetSwapInCount();
    CHECK(!accessPage(m, pid, 0, store));
    m.CompleteSwapIn(pid, 0, store);
    CHECK(m.GetSwapInCount() == n + 1);
    const PageTableEntry& e = m.page_tables_.at(pid).at(0);
    CHECK(e.valid && !e.in_swap && e.frame_id >= 0);
    const FrameEntry& f = m.frames_.at(e.frame_id);
    CHECK(f.pid == pid && f.page_no == 0 && f.retryChance && !f.pinned);
}
static void lifecycle(PageReplPolicy policy) {
    MemoryManager m(2*P,P,policy);
    CHECK(!m.frames_[0].retryChance && !m.frames_[1].retryChance);
    arrive(m,2);
    CHECK(!accessPage(m,2,1));
    CHECK(m.frames_[0].retryChance);
    CHECK(accessPage(m,2,0,true));
    m.CompleteSwapIn(2,0,false);
    CHECK(m.GetSwapInCount() == 1 && !m.frames_[0].retryChance && m.frames_[0].dirty);
    m.CompleteSwapIn(2,1,false);
    CHECK(m.frames_[1].retryChance && m.CountUsedFrames()==2);
    CHECK(!accessPage(m,2,2));
    m.FreeProcessMemory(2);
    m.CompleteSwapIn(2,2,false);
    CHECK(m.CountUsedFrames()==0 && !m.page_tables_.count(2));
    CHECK(!m.frames_[1].retryChance && m.GetSwapInCount()==2 && m.GetSwapOutCount()==0);
}
static void protect(PageReplPolicy policy) {
    MemoryManager m(2*P,P,policy);
    arrive(m,2);
    arrive(m,3);
    CHECK(accessPage(m,3));
    CHECK(m.frames_[0].retryChance && !m.frames_[1].retryChance);
    arrive(m,4);
    CHECK(m.frames_[0].pid==2 && !m.frames_[0].retryChance && m.frames_[1].pid==4);
    CHECK(!m.page_tables_.at(3).at(0).valid && accessPage(m,2));
    CHECK(m.GetPageFaultCount()==3 && m.GetSwapOutCount()==0);
}
static void bounded(PageReplPolicy policy) {
    MemoryManager m(3*P,P,policy);
    arrive(m,2); arrive(m,3); arrive(m,4);
    CHECK(accessPage(m,4));
    arrive(m,5);
    CHECK(m.frames_[0].pid==2 && !m.frames_[0].retryChance);
    CHECK(m.frames_[1].pid==5 && m.frames_[2].pid==4);
    CHECK(!m.page_tables_.at(3).at(0).valid && m.GetSwapOutCount()==0);
    if (policy == REPL_CLOCK) CHECK(m.clock_hand_ == 2);
    // Only frame 0 eligible for the next eviction; prior protection is spent.
    m.frames_[1].pinned = m.frames_[2].pinned = true;
    arrive(m,6);
    CHECK(m.frames_[0].pid==6 && !m.page_tables_.at(2).at(0).valid);
    CHECK(m.frames_[1].retryChance && m.frames_[1].pinned);
}
static void fallback(PageReplPolicy policy) {
    MemoryManager one(P,P,policy);
    arrive(one,2,true); arrive(one,3);
    CHECK(one.GetSwapOutCount()==1 && one.CountUsedFrames()==1);
    const PageTableEntry& e = one.page_tables_.at(2).at(0);
    CHECK(!e.valid && e.in_swap && !e.dirty && e.frame_id==-1);
    CHECK(accessPage(one,3));
    MemoryManager m(2*P,P,policy);
    arrive(m,2); arrive(m,3);
    m.frames_[0].pinned = m.frames_[1].pinned = true;
    CHECK(!accessPage(m,4));
    m.CompleteSwapIn(4,0,false);
    CHECK(m.GetSwapInCount()==2 && m.frames_[0].retryChance && m.frames_[1].retryChance);
    m.frames_[0].pinned = false;
    m.CompleteSwapIn(4,0,false);
    CHECK(m.GetSwapInCount()==3 && m.frames_[0].pid==4 && m.frames_[1].pid==3);
    CHECK(m.frames_[1].referenced && m.frames_[1].retryChance);
}
static void lruTie() {
    MemoryManager m(3*P,P,REPL_LRU);
    arrive(m,2); arrive(m,3);
    m.frames_[0].last_access_seq = m.frames_[1].last_access_seq = 10;
    CHECK(m.SelectVictimLRU()==0 && m.SelectVictimLRU(0)==1);
    m.frames_[1].pinned=true;
    CHECK(m.SelectVictimLRU(0)==-1);
}
static void clockOrder() {
    MemoryManager m(3*P,P,REPL_CLOCK);
    for(int pid=2;pid<=4;++pid) {
        arrive(m,pid,pid==2);
        CHECK(accessPage(m,pid));
    }
    m.frames_[0].referenced=m.page_tables_.at(2).at(0).referenced=false;
    m.frames_[2].referenced=m.page_tables_.at(4).at(0).referenced=false;
    arrive(m,5);
    CHECK(m.frames_[2].pid==5 && m.GetSwapOutCount()==0 && m.clock_hand_==0);
    CHECK(accessPage(m,5));
    CHECK(accessPage(m,2));
    arrive(m,6);
    CHECK(m.frames_[1].pid==6 && m.frames_[0].dirty && !m.frames_[0].referenced);
    CHECK(!m.page_tables_.at(2).at(0).referenced && !m.page_tables_.at(5).at(0).referenced);
    MemoryManager n(3*P,P,REPL_CLOCK);
    arrive(n,2); arrive(n,3); arrive(n,4);
    n.clock_hand_=1;
    arrive(n,5);
    CHECK(n.frames_[1].pid==3 && !n.frames_[1].retryChance);
    CHECK(n.frames_[2].pid==5 && n.frames_[0].pid==2 && n.clock_hand_==0);
}
int main() {
    for (PageReplPolicy policy : {REPL_LRU, REPL_CLOCK}) {
        lifecycle(policy); protect(policy); bounded(policy); fallback(policy);
    }
    lruTie(); clockOrder();
    std::cout << "PASS " << checks << " checks: retry, fallback, skip, lifetime, LRU, CLOCK, writeback\n";
}
