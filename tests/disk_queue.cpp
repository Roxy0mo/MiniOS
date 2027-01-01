#include "../disk/DiskManager.h"
#include <cassert>
#include <iostream>
using namespace minios;

// 单独验证出队顺序，不加载硬件库。实际响应时间由 MiniOS.exe 运行负载测量。
static int finish(HardDisk& disk) {
    DiskRequest done;
    for (int i = 0; i < 100; ++i) {
        if (disk.StepTick(done)) return done.pid;
    }
    assert(false && "request stuck");
    return -1;
}

static void checkOrder(DiskSchedPolicy policy, std::vector<int> expected) {
    HardDisk disk(0, policy);
    // PID 从 2 开始。磁头到达 50 时，40 和 60 距离相同，SSTF 应优先选择先到的 40。
    int pid = 2;
    for (int track : {50, 40, 80, 60, 20, 60})
        disk.SubmitRequest(DiskRequest(pid++, track));
    for (int id : expected) assert(finish(disk) == id);
    assert(disk.IsIdle() && disk.GetQueueLength() == 0);
}

// 先用进程 2 占住 0 号盘，再让进程 3 缺页。移除进程 2 的请求后，
// 哪块盘还忙，就说明换入请求发到了哪块盘。测试无需读取磁盘内部队列。
static void checkSwapTarget(int diskCount, bool write, bool pressure, int expectedDisk) {
    DiskManager disks(diskCount, DISK_SCAN, nullptr);
    assert(disks.RequestDiskIO(2, 0, 50));
    assert(disks.RequestSwapIn(3, 1, write, pressure));
    disks.RemoveProcessFromAllDisks(2);
    assert(disks.IsDiskBusy(0) == (expectedDisk == 0));
    assert(disks.IsDiskBusy(1) == (expectedDisk == 1));
}

static void checkSwapRouting() {
    checkSwapTarget(2, false, false, 1);  // 读缺页，允许空闲的 1 号盘帮忙。
    checkSwapTarget(2, false, true,  0);  // 同样的盘状态，高压力时暂停分流。
    checkSwapTarget(2, true,  false, 0);  // 写缺页留在 0 号盘。
    checkSwapTarget(1, false, false, 0);  // 只有一块盘时也能正确换入。

    DiskManager disks(2, DISK_SCAN, nullptr);
    assert(disks.RequestSwapIn(2, 0, false));       // 0 号盘空闲，直接使用它。
    assert(disks.IsDiskBusy(0) && !disks.IsDiskBusy(1));
    assert(disks.RequestDiskIO(3, 1, 20, true));    // 显式写入仍按指定盘号执行。
    assert(disks.IsDiskBusy(1));
    assert(disks.RequestSwapIn(4, 1, false));       // 双盘都忙，不往 1 号盘追加。
    disks.RemoveProcessFromAllDisks(3);
    assert(!disks.IsDiskBusy(1));
    disks.RemoveProcessFromAllDisks(2);
    assert(disks.IsDiskBusy(0));
}

// 模拟短进程的最后一次读写。测试只观察出队顺序，不改变服务时间。
static DiskRequest finalRequest(int pid, int track, bool write = true) {
    DiskRequest request(pid, track, false, -1, write);
    request.finishing_io = true;
    return request;
}

static void checkFinishingIO() {
    // 1 号固态盘上，进程 2 已经在写。3 在正常顺序中排第一，4、5 即将退出。
    HardDisk ssd(1, DISK_SCAN);
    ssd.SubmitRequest(DiskRequest(2, 50, false, -1, true));
    ssd.SubmitRequest(DiskRequest(3, 55, false, -1, true));
    ssd.SubmitRequest(finalRequest(4, 80));
    ssd.SubmitRequest(finalRequest(5, 90));
    assert(finish(ssd) == 2);  // 不抢占正在服务的请求。
    assert(finish(ssd) == 4);  // 允许一次优先服务。
    assert(finish(ssd) == 3);  // 下一次必须按原顺序，不能连续插队。
    assert(finish(ssd) == 5);

    // 同磁道先来的写请求必须先完成，避免后来的写入越过它。
    ssd.SubmitRequest(DiskRequest(6, 100));
    ssd.SubmitRequest(DiskRequest(7, 110, false, -1, true));
    ssd.SubmitRequest(finalRequest(8, 110));
    for (int id : {6, 7, 8}) assert(finish(ssd) == id);

    // 机械盘的扫描方向、任何盘的 FCFS 顺序均不改变。
    for (DiskSchedPolicy policy : {DISK_SCAN, DISK_FCFS}) {
        HardDisk disk(0, policy);
        disk.SubmitRequest(DiskRequest(2, 50));
        disk.SubmitRequest(DiskRequest(3, 60));
        disk.SubmitRequest(finalRequest(4, 90, false));
        for (int id : {2, 3, 4}) assert(finish(disk) == id);
    }

    // SSTF 支持短读优先，但不能用写请求替代下一笔读请求。
    HardDisk near(0, DISK_SSTF);
    near.SubmitRequest(DiskRequest(2, 50));
    near.SubmitRequest(DiskRequest(3, 51));
    near.SubmitRequest(finalRequest(4, 90, false));
    for (int id : {2, 4, 3}) assert(finish(near) == id);
    near.SubmitRequest(DiskRequest(5, 50));
    near.SubmitRequest(DiskRequest(6, 51));
    near.SubmitRequest(finalRequest(7, 90));
    for (int id : {5, 6, 7}) assert(finish(near) == id);

    // 队首先等过 7 笔，第 8 笔服务期间再来一个短任务，仍必须先取老请求。
    HardDisk aged(0, DISK_SSTF);
    aged.SubmitRequest(DiskRequest(2, 0));
    aged.SubmitRequest(DiskRequest(3, 190));
    for (int pid = 4; pid <= 10; ++pid) aged.SubmitRequest(DiskRequest(pid, 1));
    assert(finish(aged) == 2);
    for (int pid = 4; pid <= 9; ++pid) assert(finish(aged) == pid);
    aged.SubmitRequest(finalRequest(11, 2, false));
    for (int id : {10, 3, 11}) assert(finish(aged) == id);
}


// 比较双盘都忙时的两种情况。移除其他 PID 后，只有换入所在的盘还会忙。
static void checkBusyRouting() {
    for (bool hddSlower : {false, true}) {
        DiskManager disks(2, DISK_SCAN, nullptr);
        disks.RequestDiskIO(2, 0, hddSlower ? 175 : 0);
        disks.RequestDiskIO(3, 0, 25);
        disks.RequestDiskIO(4, 1, hddSlower ? 25 : 175);
        // 额外积压在目标盘上。用明显的队列差异，不假设硬件库和回退计时相等。
        for (int pid = 6; pid <= 15; ++pid)
            disks.RequestDiskIO(pid, hddSlower ? 0 : 1, 40);
        assert(disks.RequestSwapIn(5, 0, false));
        for (int pid = 6; pid <= 15; ++pid) disks.RemoveProcessFromAllDisks(pid);
        for (int pid : {2, 3, 4}) disks.RemoveProcessFromAllDisks(pid);
        assert(disks.IsDiskBusy(1) == hddSlower);
        assert(disks.IsDiskBusy(0) != hddSlower);
    }
}

// 构造读请求。left 是这笔 I/O 完成后还剩多少条指令。
static DiskRequest readWithWork(int pid, int track, size_t left) {
    DiskRequest req(pid, track);
    req.instructions_left = left;
    return req;
}

static void checkSSDOrder() {
    HardDisk disk(1, DISK_SCAN);
    disk.SubmitRequest(DiskRequest(2, 50));
    disk.SubmitRequest(readWithWork(3, 60, 7));
    disk.SubmitRequest(readWithWork(4, 70, 3));
    disk.SubmitRequest(readWithWork(5, 80, 2));
    // 5 优先一次，接下来必须先处理原队首 3。
    for (int pid : {2, 5, 3, 4}) assert(finish(disk) == pid);

    HardDisk same(1, DISK_SCAN);
    same.SubmitRequest(DiskRequest(2, 20));
    same.SubmitRequest(DiskRequest(3, 30, false, -1, true));
    same.SubmitRequest(readWithWork(4, 30, 1));
    same.SubmitRequest(readWithWork(5, 40, 2));
    for (int pid : {2, 3, 4, 5}) assert(finish(same) == pid);

    // 第 3 个进程先等 1 拍，后面不断有靠近磁头的请求到达。
    HardDisk busy(1, DISK_SCAN);
    busy.SubmitRequest(DiskRequest(2, 175));
    busy.SubmitRequest(DiskRequest(3, 190));
    DiskRequest done;
    assert(!busy.StepTick(done));
    // 让近请求一直保持两笔。只用真实步进数判断超时，不依赖某个固定的服务耗时。
    busy.SubmitRequest(DiskRequest(4, 175));
    busy.SubmitRequest(DiskRequest(5, 175));
    int next = 6;
    for (int tick = 2; tick <= 200; ++tick) {
        if (!busy.StepTick(done)) continue;
        assert(done.pid != 3);
        if (tick >= 96) {
            assert(finish(busy) == 3);
            return;
        }
        busy.SubmitRequest(DiskRequest(next++, 175));
    }
    assert(false && "no completion after deadline");
}


int main() {
    checkBusyRouting();
    checkSSDOrder();
    checkSwapRouting();
    checkFinishingIO();
    // 一个远请求与一串近请求竞争。第 8 个请求完成后应优先处理远请求。
    HardDisk busy(0, DISK_SSTF);
    busy.SubmitRequest(DiskRequest(2, 0));
    busy.SubmitRequest(DiskRequest(3, 190));
    for (int pid = 4; pid <= 14; ++pid)
        busy.SubmitRequest(DiskRequest(pid, 1));
    assert(finish(busy) == 2);
    for (int pid = 4; pid <= 10; ++pid) assert(finish(busy) == pid);
    assert(finish(busy) == 3);
    for (int pid = 11; pid <= 14; ++pid) assert(finish(busy) == pid);
    assert(busy.IsIdle());


    checkOrder(DISK_FCFS, {2, 3, 4, 5, 6, 7});
    checkOrder(DISK_SSTF, {2, 3, 5, 7, 4, 6});
    checkOrder(DISK_SCAN, {2, 5, 7, 4, 3, 6});
    checkOrder(DISK_LOOK, {2, 5, 7, 4, 3, 6});

    HardDisk disk(0, DISK_SCAN);
    disk.SubmitRequest(DiskRequest(2, 80));
    disk.SubmitRequest(DiskRequest(3, 50));
    assert(finish(disk) == 2);
    // 从 80 向下到 50 后，继续服务 30，再折返到 70。
    disk.SubmitRequest(DiskRequest(4, 70));
    disk.SubmitRequest(DiskRequest(5, 30));
    for (int id : {3, 5, 4}) assert(finish(disk) == id);

    // 取消 PID 6 的在途与排队请求后，PID 7 必须能够完成。
    disk.SubmitRequest(DiskRequest(6, 90));
    disk.SubmitRequest(DiskRequest(6, 95));
    disk.SubmitRequest(DiskRequest(7, 100));
    disk.RemoveProcess(6);
    assert(finish(disk) == 7);
    assert(disk.IsIdle() && disk.GetCompletedCount() == 5);
    std::cout << "PASS: ECT, SSD aging, bounded final I/O, swap routing, FCFS, SSTF, SCAN/LOOK order, reversal, cancellation\n";
}
