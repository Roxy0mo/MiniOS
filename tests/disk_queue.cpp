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

int main() {
    checkSwapRouting();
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
    std::cout << "PASS: swap routing, FCFS, SSTF, SCAN/LOOK order, reversal, cancellation\n";
}
