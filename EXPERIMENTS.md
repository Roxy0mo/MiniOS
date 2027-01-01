# 实验台账

## E00 · 2026-12-28 上午 · 原始框架基线

Windows，CLion 2025.2.3，CMake 4.0.2，Ninja 1.12.1，MinGW GCC 13.1.0，Debug、C++11。输入为原始 workloads/ 和内置 case 0，使用课程硬件库，未修改算法。

|入口|结果|本地原始输出（GBK）|
|---|---|---|
|MiniOS.exe --workload workloads/w1_lifecycle_ipc.wk|25 周期，完成 3 个进程，跳过 10 条指令。另在 CLion 运行 MiniOS W1，退出码 0|log/day01-w1.txt|
|tools/accept.bat|W1～W3 共 8 项失败，0/60。W2 访存 0 次，W3 跳过 15 条。W4 跳过 120 条，正确性失败，0/100|log/day01-accept.txt|
|hw_probe_demo.exe|示例运行成功，HAL ABI 202602。2 页工作集 TLB 命中 38 次、未命中 2 次|log/day01-probe.txt|

本地运行附件匹配 log/rt_*_20261228_AM.log，未上传。跳过指令时不能据此认定资源管理正确或比较性能。示例不能替代 E1 扩展实验。

后续每次记录版本、输入、策略参数、总完成时间、平均周转时间、最大带权周转时间、泄漏和原始输出路径。每次仅改变一项策略，再测组合。

## C05 · 第 5 天内存验收预演（#19）

2026-12-30 下午，Windows x64，VS 2022 Debug，课程 HAL。分别运行 `memory` 的 `eb607b0` 和组合 `32f3414` 主分支改动的隔离副本。两版 `tools/accept.bat` 均 60/60，W2 满分。LRU 与改进 CLOCK 结果在各版本内相同，页框、锁、磁盘块泄漏均为 0。

|版本/负载|总周期|平均周转|最大带权周转|缺页/换入/写回|有效访存/停顿|
|---|---:|---:|---:|---:|---:|
|memory W2|136|112.50|10.00|9/9/1|13/44|
|联调 W2|128|102.00|8.56|9/9/1|13/36|
|memory W4|682|187.22|23.96|4/4/0|64/188|
|联调 W4|478|131.17|16.59|4/4/0|64/17|
|单帧写入与只读对照|55|54.00|6.75|3/3/1 或 0|4/8|

W4 参考分分别为 72 和 100，联调版含团队 ASID 和中断优化，不归因于置换策略。W2 共尝试 22 次，减去 9 次缺页等于 13 次 MMU 调用。两版停顿均与 HAL 一致。

在工程根目录的 PowerShell 中执行：

```powershell
.\MiniOS.exe --workload workloads/w2_vm_swap.wk
Get-Content tests/page_retry.in | .\MiniOS.exe --workload tests/page_retry.wk --interactive
```

`page_retry.wk` 只有一个 4096 字节页框。第一次写地址 100，t=1 缺页阻塞且 PC=0；t=13 页 0 映入、D=1，PC 仍为 0；t=18 重试成功后 PC=1。读地址 4196 时，t=30 页 1 替换脏页 0，`status` 显示写回 1 次。t=48 页 0 以干净页换回；t=54 第四条访存直接命中；t=55 退出释放页框。时刻是当前 HAL 下的观测值，复核应以状态顺序为准。

仅在本地副本把 `STORE 100` 改为 `LOAD 100`，两种策略均保持 7 次尝试、3 次缺页、3 次换入，写回从 1 变为 0。模拟器只记录交换区状态和写回计数，未提交单独的物理写请求。独立 `tests/memory_paging.cpp` 回归通过。原始输出分别留在 `log/C05/`、`build/verify19/log/C05/`。

## C04 · 2026-12-30 下午 · 提前开展第 4 天置换对照（#15）

基于 `9d51935`，另在 `492476c` 隔离副本上构建验证，两份汇总一致。Windows x64、VS 2022 Debug、HAL ABI 202602。在根目录构建 MiniOS 后运行 `python tools/compare_pages.py` 和 `tools/accept.bat`。每组独立运行 3 次，核对配置、访存、换入、周期分解和泄漏。24 次对照结果可重复，所有泄漏计数为零。本地原始输出及汇总在 `log/page-comparison/`。

同一负载只通过 `--page-policy lru` 或 `--page-policy clock` 改变置换策略。均使用 4096 字节页、MLFQ 和 SCAN。W4 使用 8 帧双盘，其他组使用 3 帧单盘。两组单进程重访负载依次写页 0、读页 1、2、3，最后读页 0 或页 1 并退出。

|负载|策略|缺页/写回|访存停顿|中断/空闲|总周期|平均周转|最大带权周转|
|---|---|---:|---:|---:|---:|---:|---:|
|W2|两者|9/1|44|45/23|136|112.50|10.00|
|W4|两者|4/0|188|280/30|682|187.22|23.96|
|重读页 0|LRU|5/1|16|25/36|88|87.00|7.91|
|重读页 0|CLOCK|4/0|16|20/29|75|74.00|7.40|
|重读页 1|LRU|4/1|16|20/29|75|74.00|7.40|
|重读页 1|CLOCK|5/0|16|25/35|87|86.00|7.82|

换入页 3 时，LRU 写回并淘汰页 0，CLOCK 保留脏页 0、淘汰页 1。重读页 0 时 CLOCK 少 13 周期，重读页 1 时却多 12 周期。两个重访组均有 5 次有效访存，停顿与 HAL 一致；多出来的时间来自重试、中断和 I/O 等待。写回仅模拟交换状态及计数，没有单独写盘延迟。W4 仅 4 次缺页，未显示更换默认策略的收益。默认配置自检 60/60，W4 参考 72/100。

## C03 · 2026-12-30 上午 · DRAM 步长（#11）

以 `9e1e79e` 为基线，VS 2022 x64 Debug、HAL ABI 202602。2/4 页、3 个起点、24 个步长、3 次重复，逐次核对 17,280 条记录。四页步长 5、2、6 的预热后均值为 1、3.5、6 周期，40 次内分别冲突 0、19、39 次。见 [复现和分析](docs/day03/dram.md) 与 [逐次数据](docs/day03/dram.csv)。原始 CSV 和运行附件留在本地。默认探测入口运行正常，`tools/accept.bat` 基础 60/60、W4 参考 72/100。

## C02 · 2026-12-29 上午 · 请求分页（#7）

基于 `05ab731`，Windows x64、VS 2022 Debug，课程 HAL。`MiniOS.exe --workload workloads/w2_vm_swap.wk` 使用 3 帧、4096 字节/页、MLFQ、SCAN。另将副本 `build/w2-clock.wk` 的 CONFIG 第 5 个数从 0 改为 1，仅切换置换策略。

|策略|周期|平均周转|最大带权周转|访问/缺页|换入/写回|完成进程|帧/锁/块泄漏|
|---|---:|---:|---:|---:|---:|---:|---|
|LRU|136|112.50|10.00|22/9|9/1|2|0/0/0|
|改进 CLOCK|136|112.50|10.00|22/9|9/1|2|0/0/0|

- 两次均无跳过，22 次尝试减 9 次缺页等于 13 次 MMU 调用。初测停顿 57，比 HAL 多 13；扣除每次已计入的执行周期后，内核与 HAL 均为 44。总周期为执行 24、访存停顿 44、中断 45、空闲 23。
- 独立编译 `tests/memory_paging.cpp` 与 `mem/MemoryManager.cpp`，验证 LRU 重访、CLOCK 清洁页优先与第二次机会、单帧脏页重载、重复及迟到回调、PID 隔离与复用。全部通过。本地 MSVC Debug CRT 在 100 轮模块测试前后无堆净增长；该检查不覆盖整个内核。
- `tools/accept.bat`：W2 三项 20/20，基础合计 20/60。W1、W3 分别跳过 10、4 条，W4 跳过 2 条，未通过。原始输出仅在本地 `log/C02-*.txt`。

### C02 联调 · 仅隔离目录

在 `05ab731`（含进程和磁盘）上组合 C 的 `bdcffd6` 与设备分支 `b9b3315`（#26），用同一套 VS 2022 Debug 构建。以下结果依赖 #26，未将该分支并入 memory。

- `tools/accept.bat`：W1～W3 共 8 项通过，60/60，无跳过，页框、锁、磁盘块均无泄漏。W1 完成 4 个进程、恢复 1 次死锁；W2 仍为 22 次访问、9 次缺页、1 次写回；W3 完成 4 个进程、寻道 235。
- `MiniOS.exe --case 0`：W4 正确性通过，参考分 72/100。完成 18 个进程，682 周期，平均周转 187.22，最大带权周转 23.96；MMU 调用 64 次，停顿 188 周期与 HAL 一致，泄漏 0/0/0。
- `MiniOS.exe --workload tests/paging_deadlock.wk`：两进程各持一把锁并写入各自第 0 页，随后互等。强退后存活进程再次读第 0 页。44 周期完成 2 个进程，平均周转 39.00，最大带权周转 7.00；5 次尝试、2 次换入、3 次有效访存，死锁检测和恢复各 1 次，泄漏 0/0/0。
- `device_locks.wk`、`disk_io.wk`、`blocks.wk` 均正常结束，磁盘块测试按预期拒绝超额申请。原始输出只保存在本地 `log/20261229/integration/`。

## C01 · 2026-12-28 下午 · 内存接口基线（#3）

`0fd6893`，Windows x64，CMake + VS 2022，MSVC 19.44 Debug。首次构建触发 `MemberConfig.h` 身份检查（C2338），补齐本地配置后构建成功。使用原始负载和默认策略，两次运行退出码均为 0。

|负载|周期|完成进程|平均周转|最大带权周转|跳过指令|页框/锁/磁盘块泄漏|
|---|---:|---:|---:|---:|---:|---|
|W1|25|3|21.00|23.00|10|0/0/0|
|W2|15|2|12.50|14.00|13|0/0/0|

`tools/accept.bat`：W1～W3 共 8 项失败，0/60；W4 跳过 118 条，未通过正确性校验。W2 访存、缺页、换入和换出均为 0，不能据此判定分页或回收正确。原始输出仅保存在本地 `log/` 下的 `w1_lifecycle_ipc.txt`、`w2_vm_swap.txt` 和 `C-accept.txt`。

单独链接原工程 `MemoryManager.obj`，新建 `MemoryManager(12288, 4096, REPL_CLOCK)`，模拟 W2 首次写入。`TryAccess(1, 100, true, page)` 得到页号 0、命中、访问 1 次、缺页 0 次；随后直接调用 `CompleteSwapIn(1, page, true)`，换入 0 次、占用 0 帧。预期首次缺页、完成后占用 1 帧，当前未通过。此检查不经过内核调度与磁盘回调，无整机性能数据。本地输出：`log/C-mem-check.txt`。

## E01 · 2026-12-28 上午 · 磁盘块接口

基于 72ef077 的工作区，修改 disk/DiskManager.cpp 和 kernel/Kernel.cpp。使用 CLion Debug 的 CMake 构建目录和 Dev-C++ 5.11 附带的 MinGW GCC 4.9.2（按 MiniOS.dev 所列 cpp 用 -std=c++11 命令行编译，未在该 IDE 按 F9）。两套程序均运行 [五步负载](tests/blocks.wk)，[复现步骤](docs/INTERFACES.md)。

- 两次均得到双盘空闲数 (58,64) → (59,64) → (59,64) → (59,60) → (64,64)。第 3 步空间不足，未改变分配状态。
- CLion 构建另测满盘、重复释放、越界、零数量、错误盘号、再分配和退出。9 步中 5 次预期拒绝，盘 0 最终空闲 64 块。
- tools/accept.bat 仍为 0/60。W1 跳过 10 条，W2 访存 0 次，W3 跳过 15 → 12 条，寻道量为 0。W4 跳过 120 → 118 条，未通过正确性检查。W3 空间得分依赖设备和读写检查通过。
- 本地原始输出在 log/day01-blocks/ 下的 clion.txt、dev.txt、bounds.txt、accept.txt，边界输入为 bounds.wk。未提交个人日志。

## E02 · 2026-12-28 下午 · 成员 D 初始工程与接口基线

环境：Windows，PowerShell；`C:\MinGw\bin\g++.exe` 6.3.0，参数 `-std=c++11 -static`。成员配置 `common/MemberConfig.h` 仅保存于本地，角色为 D，未纳入版本控制。

构建命令（工程根目录）：

~~~powershell
C:\MinGw\bin\g++.exe -std=c++11 -static -I. main.cpp common/KernelRuntime.cpp proc/PCB.cpp proc/ProcessManager.cpp mem/MemoryManager.cpp dev/DeviceManager.cpp disk/DiskManager.cpp kernel/WorkloadLoader.cpp kernel/Kernel.cpp -o MiniOS.exe
C:\MinGw\bin\g++.exe -std=c++11 -static -I. probe/hw_probe_demo.cpp -o hw_probe_demo.exe
~~~

两次构建退出码均为 0。`MiniOS.dev` 列出的 21 个工程单元与当前文件一致，C++ 编译参数为 `-std=c++11`，输出名为 `MiniOS.exe`。当前终端环境未检测到 Dev-C++ 5.11 与 CLion 图形界面，因此只完成命令行构建和工程文件兼容性核对，IDE 内 F9 运行待安装环境复核。

| 入口 | 退出码 | 初始框架实测 | 本地输出 |
|---|---:|---|---|
| `MiniOS.exe --workload workloads/w1_lifecycle_ipc.wk --trigger day01-d-w1` | 0 | 25 ticks，完成 3 个进程，跳过 10 条指令，泄漏 0/0/0 | `log/day01-d-w1-console.txt` |
| `MiniOS.exe --workload workloads/w2_vm_swap.wk --trigger day01-d-w2` | 0 | 15 ticks，完成 2 个进程，跳过 13 条指令，泄漏 0/0/0 | `log/day01-d-w2-console.txt` |
| `MiniOS.exe --workload workloads/w3_dev_disk.wk --trigger day01-d-w3` | 0 | 21 ticks，完成 4 个进程，跳过 12 条指令，泄漏 0/0/0 | `log/day01-d-w3-console.txt` |
| `hw_probe_demo.exe` | 0 | HAL ABI 202602；2 页工作集 TLB 命中 38、未命中 2 | `log/day01-d-probe-console.txt` |

KernelRuntime 已按本地身份生成 `log/rt_<学号>_20261228_PM.log`。个人配置、运行日志与 `.exe` 均为本地附件，未提交到 Git。上述跳过指令是初始 TODO 的预期结果，不能视为 D 模块功能通过；第 2 天实现 `DeviceManager` 后再由 W1～W3 与 `tools/accept.bat` 验证。

接口梳理形成 [设备与锁接口文档](docs/DEVICE_LOCK_INTERFACES.md)，并暴露出两项需在 #5/#6 联调确认的契约风险：阻塞型 `DEV_REQ/LOCK` 请求被接受后 PC 只能前进一次；`OnProcessBlocked` 已触发调度切换后，`ExecuteOneCpuCycle` 末尾无条件 `OnClockTick` 可能把时间片计到新进程。

## Day 1 合并后自检 · 2026-12-28 22:11:03

组长在 main（aac3b16）手动执行 tools/accept.bat。按本机 log/rt_*_20261228_PM.log 中构建时间 22:07:38、trigger=accept 的四组 BENCH_DONE 与上午 11:05:13 的 AM 记录比较。仅分析已有日志，分数根据 tools/accept.py 判定。

|负载|周期|完成进程|跳过指令|平均周转时间（周期，合并前 → 后）|
|---|---:|---:|---:|---:|
|W1|25|3|10|21 → 21|
|W2|15|2|13|12.5 → 11.5|
|W3|21|4|12|14.75 → 15|
|W4|303|17|118|52.82 → 53|

四组周期、完成数、跳过数均未改变，日志泄漏计数均为 0。W3 最大带权周转时间 19 → 20。基础 0/60，W4 正确性失败，参考 0/100。内核尚未接入 FORK、WAIT 等 9 条指令，无法据此确认各模块正确性。静态检查发现 EXIT 后可能提前扣减下一进程的时间片，合并前也存在，需对照单步验证。五步磁盘测试另行核对。

## E02 · 2026-12-29 上午 · 磁盘读写与调度

在 main 的 aac3b16 工作区用 CLion 内置 GCC 13.1.0、CMake Debug 编译。Dev-C++ 5.11 自带 GCC 4.9.2 按 MiniOS.dev 源文件清单以 C++11 编译复测。两套构建的 disk_io 和 W3 输出分别一致。所有本次原始文件在本地 log/day02-am/。

- before.txt 和 w3.txt 分别为 W3 改动前后。硬件磁盘调用 0 → 8，寻道量 0 → 365，跳过指令 12 → 4，周期 21 → 73。新增真实 I/O 耗时，不能据此评价优化。剩余 4 条均为 DEV_REQ。4 个进程完成，泄漏计数全为 0，服务周期合计和执行周期均为 21。
- queue.txt、dev-queue.txt 来自 tests/disk_queue.cpp，独立检查 FCFS、SSTF 同距离先到优先、扫描折返、同磁道顺序和在途请求取消后继续出队。未加载 HAL，不能代表硬件性能。课程未给出磁道端点，SCAN 与 LOOK 均按最远等待请求折返，不模拟到物理端点的空驶。
- io.txt、dev-io.txt 和 step.txt 对应 tests/disk_io.wk。四次读写、四个进程完成、执行 8 周期、中断 20 周期、空闲 1 周期、总计 29 周期，寻道量 180。首步 PID 2 为 BLOCKED_IO，PC 已到 1。blocks.txt 的五步空闲块数通过回归。
- exit.wk 与 block.wk 验证 RR 时间片。首轮脚本多发 show p 导致重复快照，见 quantum-exit.txt。只发 step 2、step 后，两组在 Tick 2 仍运行 b，Tick 3 转到 c，见 rr-exit.txt、rr-block.txt。
- tools/accept.bat 结果见 accept.txt，基础 0/60，W4 跳过 66 条，正确性未通过。尚不能确认三处预设缺陷全部修复。

### Windows PowerShell 复现

在工程根目录使用 CLion 内置 MinGW，先构建 MiniOS 目标。独立队列测试单独编译，不加入主程序。

~~~powershell
$compiler = 'D:\APP\biacheng\C\Clion\CLion 2025.2.3\bin\mingw\bin\g++.exe'
& $compiler -std=c++11 -static tests/disk_queue.cpp disk/DiskManager.cpp -o .\disk_queue.exe
.\disk_queue.exe
.\MiniOS.exe --workload tests/disk_io.wk
.\MiniOS.exe --workload workloads/w3_dev_disk.wk
.\tools\accept.bat
~~~

## D02 · 2026-12-29 上午 · 设备管理与死锁恢复（#8）

在 main `05ab731` 上修改 `dev/DeviceManager.h/.cpp`，并在 `kernel/Kernel.cpp` 接入 `DEV_REQ`、`LOCK`、`UNLOCK`、`FORK`、`WAIT` 与周期死锁恢复。`DeviceManager` 实现独占设备 FIFO、假脱机容量 3、8 把互斥锁、基于等待图的三色 DFS、最大 PID victim 选择及可重复执行的退出清理。构建和运行使用 `C:\MinGW\bin\g++.exe` 6.3.0，`-std=c++11 -static`；`accept.py` 由临时 Python 3.12.8 执行。

~~~powershell
C:\MinGW\bin\g++.exe -std=c++11 -static -I. tests/device_manager.cpp dev/DeviceManager.cpp -o device_manager_test.exe
.\device_manager_test.exe
C:\MinGW\bin\g++.exe -std=c++11 -static -I. main.cpp common/KernelRuntime.cpp proc/PCB.cpp proc/ProcessManager.cpp mem/MemoryManager.cpp dev/DeviceManager.cpp disk/DiskManager.cpp kernel/WorkloadLoader.cpp kernel/Kernel.cpp -o MiniOS.exe
python tools/accept.py
~~~

| 入口 | 结果 | 泄漏 | 本地输出 |
|---|---|---:|---|
| `device_manager_test.exe` | 通过：假脱机补位、独占 FIFO、锁去重/移交、等待环、无环图、退出幂等清理 | — | `log/day02-am/device-manager-test.txt` |
| `tests/device_locks.wk` | 18 ticks，完成 2，跳过 0，死锁 Det=1/Rec=1 | 0/0/0 | `log/day02-am/device_locks.txt` |
| W1 `w1_lifecycle_ipc.wk` | 26 ticks，完成 4，跳过 0，Det=1/Rec=1 | 0/0/0 | `log/day02-am/w1.txt` |
| W3 `w3_dev_disk.wk` | 63 ticks，完成 4，跳过 0，Seek=235 | 0/0/0 | `log/day02-am/w3.txt` |
| W2 `w2_vm_swap.wk` | 回归：15 ticks，完成 2，跳过 13 | 0/0/0 | `log/day02-am/w2.txt` |
| `tests/disk_io.wk` | 回归：29 ticks，完成 4，跳过 0 | 0/0/0 | `log/day02-am/disk_io.txt` |
| `tests/blocks.wk` | 回归：5 ticks，完成 1；空间不足告警符合预期 | 0/0/0 | `log/day02-am/blocks.txt` |
| `tools/accept.py` | **40/60**：W1 20/20、W3 20/20；W2 0/20；W4 正确性失败（Skipped=64，Completed=18） | 0/0/0 | `log/day02-am/accept.txt` |

W1 在接入 B 的 `FORK/WAIT` 分发后由跳过 2 条变为跳过 0；W3 在接入 D 的 `DEV_REQ` 后由跳过 4 条变为跳过 0。W1、W3、锁自测均实测零泄漏；独立 `tests/disk_queue.cpp` 的 FCFS/SSTF/SCAN/LOOK、折返和取消测试也通过。W2 仍是 0 次访存，说明 C 的请求分页与内核 `LOAD/STORE` 尚未联调，属于下一项阻塞；W4 剩余 64 条跳过来自 `LOAD/STORE`。个人运行日志留在 `log/rt_<学号>_20261229_AM.log` 与 `log/rt_<学号>_20261229_PM.log`，未提交到 Git。同步删除 #23 遗留的学号文本。

## E03 · 2026-12-29 下午 · 内核指令与回调

基线为 leader 的 2581039，未拉取组员新代码。CLion 自带 GCC 13.1.0、CMake Debug，另用 Dev-C++ 5.11 所附 GCC 4.9.2 按 MiniOS.dev 清单命令行编译。以下输出保存在本地 log/day02-pm/，dev- 前缀为第二套编译器的结果。

### 真实程序与课程自检

- 两套构建运行 tests/fork_wait.wk、tests/disk_io.wk 与 W1～W4，六组分别输出一致（family、io、w1～w4 的 txt）。磁盘块五步测试通过（blocks.txt）。
- 复现父子进程时，在 Windows PowerShell 工程根目录运行 `.\MiniOS.exe --workload tests/fork_wait.wk --interactive`，依次输入 step 2、step 3、run、quit。fork.txt 中第 2 周期父进程 WAITING、子进程从 PC=1 开始，第 5 周期父进程恢复，7 周期完成 2 个进程。
- tools/accept.bat 实测 34/60（accept.txt）。W1 得 14，死锁检测和恢复均为 0。W2 得 0，13 次访问、0 次缺页。W3 得 20，寻道量 365，设备仍为占位实现。四组泄漏计数均为 0，尚不足以确认真实资源清理。
- W4 显示 100/100，但 MmuCalls=0，MinMmu=64，未完成真实访存，排除出性能对照。硬件独立测量 cycles.cpp 与 cycles.txt 的三次访问总周期/额外停顿为 5/4、1/0、1/0。

### 模拟接口隔离测试

本地 make_stubs.py 仅生成独立测试用的 C/D 替身，check.cpp 链接实际 Kernel、DiskManager 和进程模块。check.txt 验证一次写缺页后重试、4 周期停顿、设备唤醒、模拟等待环 [3,2] 终止 PID 3 并恢复幸存进程。替身未参与 MiniOS.exe 构建、课程自检或评分。

## E04 · 2026-12-29 四人联合自检

以 main 05ab731（含 #25）为基底，采用 #28 d6e5e11 的 Kernel.cpp、内存头文件和进程测试，#26 b9b3315 的设备模块与测试，#27 7b8267d 的内存实现与测试。内核同名分支不重复插入。独立工作树验证，未合入远端。

|入口|结果|
|---|---|
|W1|20/20，完成 4 个进程，25 周期，死锁检测及恢复各 1 次|
|W2|20/20，22 次访问，9 次缺页，1 次换出、9 次换入，136 周期|
|W3|20/20，4 个进程完成，寻道量 235，63 周期|
|W4|72/100，682 周期，平均周转 187.22，最大带权周转 23.96。硬件访存 64 次，停顿 188 周期，中断 280 周期|

CLion 附带 GCC 13.1.0（CMake Debug）和 Dev-C++ 5.11 附带 GCC 4.9.2（按 MiniOS.dev 清单命令行编译），C++11。5 个 tests/*.wk 和四个公开测试的输出逐字节一致，W1～W4 资源泄漏均为 0。另通过设备、内存、磁盘三个独立测试，磁盘块五步检查、双环恢复检查通过。未运行教师端 T1～T4。

本地证据保存在独立工作树 log/integration/，accept.txt 为实际 tools/accept.bat 输出，dev- 前缀为第二套构建输出，two-cycles.wk 为双环测试输入。工作树根目录下双击 tools/accept.bat 可复测。

## E05、E06 · 2026-12-30 上午

leader b92466c 工作区，C++11，CLion MinGW GCC 13.1.0 Debug 和 Dev-C++ 5.11 附带 GCC 4.9.2 命令行。自检 8 项通过、零泄漏，W4 为 682 周期、187.22 周期、23.96 倍，参考 72/100。未运行教师端测试。

[双盘与四类对照实验](docs/day03/README.md)及[脱敏输出](docs/day03/measurements.txt)。本机原件位于 log/day03-am/，accept.txt 为自检，clion-isolated.txt、repeat-isolated.txt 和 dev-isolated.txt 逐字节一致。Studio 的 run_hardware_probe(True) 重新编译运行，逐行一致。clion-paired.txt 保留未隔离磁盘状态的中间实验。组员独立结果待核对。

## E07 · 稀疏唤醒

2026-12-30 上午，MinGW GCC 13.1.0，独立测试 9 个窗口。窗口 0、4、8 的第二次阻塞至唤醒分别为 3、7、19 周期，唤醒到执行为 5、5、7 周期。见 [E07](docs/day03/README.md) 及 log/day03-am/resume-timed.txt。
## E08 · 2026-12-30 下午独立联调

基于 leader aefec02，在本地 log/day03-pm/integration 下用归档副本组合 [C 的 #29](https://github.com/Roxy0mo/MiniOS/pull/29)（9d51935）及 [D 的 #30](https://github.com/Roxy0mo/MiniOS/pull/30)（9a1c069）。仅整合源码、测试、CMake 和专项文档。C 的探测程序按共同基线 9e1e79e 三方合并，无源码冲突。各分支共有的进度文件留待正式合并时处理。以下数据由组长机 CLion MinGW GCC 13.1.0、C++11、CMake Debug 与课程 HAL 202602 实测。

|项目|操作和结果|本地证据（log/day03-pm/）|
|---|---|---|
|B [#10](https://github.com/Roxy0mo/MiniOS/issues/10)|process 分支仍为 b46d408。按评论独立编写 [重放程序](tests/asid_replay.cpp)，两个进程各两页，800 次访问，Q=2、4、8、16、32，ASID 关/开共十组均与公布值一致。未验证 B 的源码。|[数据副本](docs/day03/asid-replay.csv)|
|C|合并后默认探测输出与上午一致。加 --dram-stride 后以 2/4 页、3 个基址、24 种步长、3 轮、40 次访问生成 17280 行。summarize_dram.py 汇总的 48 行逐行等于 #29 表格。|probe.txt、dram-trace.csv、dram.csv|
|D|apic_probe --events 的 18 组中断记录与组长相同。apic_wait 和 irq_resume 各自独立运行窗口 0～8，九组时刻一致。动态序列 0、4、2、6 累计重配 28 周期。|apic.txt、leader0～8.txt、device0～8.txt|
|回归|三项独立测试通过。blocks、device_locks、disk_io、fork_wait、paging_deadlock 五个负载结束时均无泄漏。blocks 第三次申请按设计失败。自检 8/8、60/60，W4 为 72/100。|同名 txt 和 accept.txt|

### 三处缺陷的核查依据

1. **切换时误扣时间片**。在独立副本中只将 ExecuteOneCpuCycle 末尾恢复为原始无条件 OnClockTick，其他代码不变。加载 [三进程用例](tests/dispatch_day03.wk)，执行 step 2、show p。首进程读盘阻塞后，旧逻辑让 PID 3 提早轮转，PID 4 运行。当前 PID 3 仍运行，PID 4 就绪。见 control.txt、fixed.txt。
2. **取消活动磁盘请求后队列停滞**。原始 RemoveProcess 清空当前请求却不启动下一项。当前 disk_queue 测试移除 PID 6 后 PID 7 正常完成，见 disk_queue.txt。
3. **退出后残留页表和页框状态**。原框架只清零页框 PID。现在清理页框并移除页表，memory_paging 覆盖 PID 复用、延迟回调及其他进程隔离。见 memory_paging.txt。

第 2、3 项以原始代码核对和当前版本回归为依据。上述为小组排查结论，未经教师逐项确认。

在 Windows PowerShell 项目根目录、MinGW 的 g++ 已加入 PATH 时，可运行以下命令复核 B 的公布参数。时钟测试使用交互模式依次输入 step 2、show p、run、quit。

~~~powershell
g++ -std=c++11 -static tests/asid_replay.cpp -o build/asid_replay.exe
.\build\asid_replay.exe
.\MiniOS.exe --workload tests/dispatch_day03.wk --interactive
~~~

## D03 · 2026-12-30 上午 · APIC 中断开销（#12）

基于 `main 9e1e79e` 和 HAL ABI 202602，在 MinGW GCC 6.3、C++11、`-static` 下运行独立探测 `probe/apic_probe.cpp` 与 `tests/apic_wait.cpp`。固定 20 次事件，窗口 0～8、间隔 1/16；另做动态切换、真实内核阻塞唤醒和 256 周期访存+双盘跨层对照。组长 E06/E07 的对应关键值与本机结果一致。

- 密集间隔 1：窗口 0 服务 100 周期，窗口 4/5 降至 20（减少 80%，送达 20→4），窗口 6～8 为 21。
- 稀疏间隔 16：窗口 0～5 为 100，窗口 6～8 为 140；无合并收益且过大窗口增加单次服务代价。
- 动态切换：稳定窗口 4 的服务+重配为 32；`0→4→2→6` 和 `0→2→0→2` 分别为 70、88，四次短间隔切换消耗 28 个重配周期。
- 真实内核等待：窗口 0/4/6/8 的第二次阻塞到唤醒为 3/7/13/19，唤醒到执行为 5/5/7/7。
- 跨层固定序列：窗口 0→8 时 IRQ 服务 410→154、访存周期 2154→2098，但磁盘完成数和时序随窗口改变，不能单独归因于访存硬件。
- 结论：密集突发候选窗口 4、稀疏阶段回落到 0，并设置滞回避免频繁切换；第四天再用 W4 对照窗口与调度/磁盘策略，保持 W1～W3 60/60 和零泄漏前置条件。

代码、参数和完整表见 [APIC 探测文档](docs/day03/apic.md)；本机原始输出在 `log/day03-am/apic_probe.txt`、`apic_probe-events.txt`、`apic_wait.txt`，未提交。

## 12-30 下午 · A+E 提前验证 #13

[参数和结果](docs/day04/README.md)。本机 log/day03-opt/ 下按 CSV 名称分目录保存 accept.txt 和 W4.txt。最初 adaptive/ 测试因改动 Kernel.h 后复用旧对象文件而异常退出，未计入 23 组。将头文件纳入缓存键，重编后得到 adaptive_clean 和 adaptive_asid，主工程独立复核一致。学生库综合负载只支持 --case 0，W1～W3 通过 --workload 加载。

最终证据见 final-accept.txt、final-W4.txt、final-*.txt、dev-*.txt。8 个 tests/*.wk 均运行结束，零跳过、零泄漏，blocks 的空间不足为预期警告。稀疏、短双盘和 disk_io 的原版及固定方案输出见 base-*、static-*。主工程和副本运行日志分别存放，不拼接。

## D04 · 2026-12-31 · 动态中断策略复核与调参（#16）

基于 `main 32f3414`（组长 #33：ASID 开、双盘忙窗口 4、空闲 32 周期关闭），在 `kernel/Kernel.cpp` 增加 `MINIOS_IRQ_DYNAMIC_WINDOW` 与 `MINIOS_IRQ_QUIET_TICKS` 编译参数，默认值保持 4/32 不变。MinGW GCC 6.3、C++11、`-static`；固定其他参数做独立消融。

|空闲阈值 q|W4 总周期|平均周转|最大带权周转|IRQ 周期|重配周期|参考分|
|---:|---:|---:|---:|---:|---:|---:|
|4|556|163.39|26.41|313|68|96|
|8|519|136.39|20.94|274|44|100|
|16|490|138.61|19.76|242|12|100|
|24|478|131.17|16.59|234|4|100|
|**32**|**478**|**131.17**|**16.59**|**234**|**4**|**100**|
|48|478|131.17|16.59|234|4|100|
|64|478|131.17|16.59|234|4|100|
|96|478|131.17|16.59|234|4|100|

动态窗口（q=32）对照：w2=478/137.56/20.94，w3=504/135.67/16.96，w4=478/131.17/16.59，w5=462/131.50/16.41，w6=633/155.56/21.92。w5 的 W4 总周期略低，但 `disk_io` 36→42、平均周转和稀疏等待更差；w2 的 `disk_io` 32 最好但 W4 长尾退化；w6 明显回退。选择保留组长窗口 4。

最终默认策略回归：W1/W2/W3 **60/60**、零泄漏；W4 **478 周期、平均周转 131.17、最大带权周转 16.59、IRQ 234、参考分 100/100**；W1 死锁 Det=1/Rec=1，`tests/device_locks.wk` 18 周期 Det=1/Rec=1，`tests/paging_deadlock.wk` 40 周期 Det=1/Rec=1，泄漏均 0/0/0。`irq_sparse/irq_dual/disk_io` 为 38/77/36 周期。完整表、原始输出和复现命令见 [动态中断调参文档](docs/day04/apic_tuning.md)、[quiet_tuning.csv](docs/day04/quiet_tuning.csv)、[window_tuning.csv](docs/day04/window_tuning.csv)。

## D05 · 2027-01-01 · 设备与死锁模块最终验收（#20）

在最新 `main da5aabd`（PR #32/#34/#35 已合并）上重新编译并验收。MinGW GCC 6.3、C++11、`-static`、HAL ABI 202602。

|入口|结果|泄漏|
|---|---|---|
|`tools/accept.py`|W1～W3 **60/60**；W4 正确性通过、**448 周期、119.39、17.47、IRQ 204、参考分 100/100**|0/0/0|
|W1|25 周期，4 进程，Det=1/Rec=1|0/0/0|
|W3|62 周期，4 进程|0/0/0|
|`tests/device_locks.wk`|18 周期，Det=1/Rec=1|0/0/0|
|`tests/paging_deadlock.wk`|40 周期，Det=1/Rec=1|0/0/0|
|`tests/blocks.wk`|5 周期，第三次空间不足为预期告警|0/0/0|
|`tests/disk_io.wk`|36 周期|0/0/0|
|`tests/irq_sparse.wk`|38 周期|0/0/0|
|`tests/irq_dual.wk`|77 周期|0/0/0|

`device_manager_test`、`deadlock_demo`、`memory_paging_test`、`disk_queue_test` 均通过。`deadlock_demo` 输出显示等待环 `[2,3]`、victim=3、恢复后无环、锁数量从 2 降至 0、唤醒回调 1 次且无重复唤醒。完整原始证据见 [第五天验收文档](docs/day05/acceptance.md)、`raw.txt` 与 `acceptance.csv`；个人报告、Word 日志和 AM/PM 运行附件保留本地。

## 2026-12-31 · 组长复测

恢复课程原始 main.cpp。页面策略对照单独使用 CLion 的 page_experiment 构建目标，编译后从项目根目录运行 python tools/compare_pages.py。默认 MiniOS 不再接受实验参数。

磁盘 0 未完成请求至少 3 个且盘 1 空闲时，只将读缺页分流。SSTF 队首等待 8 次完成事件后优先服务。CLion MinGW 13.1 Debug 的磁盘队列测试通过，W1～W3 为 60/60，W4 为 448 周期、119.39、17.47，参考分 100。页面对照 24 次通过。

50 组自建负载（读、磁盘、混合、写、SSD 各 10 组）逐项匹配复测版。平均总周期 363.48 → 350.08，平均周转 228.218 → 218.556，最大带权周转均值 42.353 → 38.859。27 组更快，20 组不变，3 组较慢。平均 GC 和节流未下降。原始输入和输出保留在本地组长复测目录 raw/fresh_base 与 raw/fresh_final。教师端 T1～T4 尚未复评。

## D06 · 2026-12-31 · 教师反馈后的密集中断触发

教师自动评测：基础 60/60、零泄漏，T1～T4 优化效能 27/100（10/30），诊断 IRQ 开销偏高和 SSD GC 频繁。基于 `main 00585da`，保留双盘忙窗口 4/空闲 32，新增中断密度触发 `MINIOS_IRQ_BURST_COUNT=4`、`MINIOS_IRQ_BURST_GAP_TICKS=2`；连续 4 次中断间隔≤2 才开启窗口 4，重配成本直接计入 IRQ 周期。

|方案|W4 周期|SSD 读突发|SSD 写突发|SSD 混合|HDD 突发|稀疏|双盘|disk_io|W3|
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
|原策略|448|100|112|104|110|38|77|36|62|
|G2K2|448|81|154|89|110|38|77|36|62|
|G2K3|448|100|96|108|110|38|77|36|62|
|**G2K4**|**448**|**100**|**101**|**104**|**110**|**38**|**77**|**36**|**62**|
|G2K5|448|100|112|104|110|38|77|36|62|

默认编译最终验证：W1～W3 60/60、零泄漏；W4 448、119.39、17.47、IRQ 204、参考分 100/100；SSD 写突发 112→101、IRQ 80→69、最大带权 22.20→20.00；W1/device_locks/paging_deadlock 仍 Det=1/Rec=1、零泄漏。不修改 `main.cpp`。完整说明见 [密集中断返修文档](docs/day04/irq_density_rework.md)、[结果表](docs/day04/irq_density_results.csv) 与 [原始输出](docs/day04/irq_density_raw.txt)。教师端 T1～T4 尚未复评，需组长用新包测试。

## 2026-12-31 退回后的性能复测（C）

基线为 GitHub main `00585da`，Windows MSVC x64 Debug，同一组原始 DLL。T 为总周期，R 为平均周转，W 为每组最大带权周转；多组取算术均值。运行 `tools/accept.bat`，另用 `python tests/mixed_perf.py build/dec31base.exe MiniOS.exe` 比较保留的旧版与重新构建的新版。24 组种子 0～23，每组 18 个进程；本地交叉测试另有 20 组（种子 302700～302719，5 RR、15 MLFQ，含密集 SSD 写）。两批用于选型，不能推断教师端成绩。

|负载|T 前→后|R 前→后|W 前→后|IRQ 前→后|空闲前→后|
|---|---:|---:|---:|---:|---:|
|W4|448→439|119.39→119.56|17.47→18.29|204→189|43→49|
|24 组混合|445.542→435.917|245.048→238.815|68.225→60.946|156.833→145.792|3.458→3.833|
|20 组交叉|534.4→525.4|313.497→300.890|76.325→65.297|193.35→176.2|12.3→19.7|

仅提前分流时 W4 为 481 周期，仅窗口 5 时为 442 周期、R 127.00；组合并提前首次老化后采用表中版本。20 组中 T、R、W 分别有 12、16、11 组改善；最差单组 T 增加 76 周期。平均 GC 仍为 1.3，热节流 0.25→0.35，未解决写密集时的热开销。

W1～W3 自检 60/60，W4 参考 100/100。tests 下 9 个 wk 都完成且资源归零，disk_io 36→42，其余总周期不变。page_retry 缺页 3、写回 1；paging_deadlock 检测并恢复 1 次。blocks 的超额分配警告符合预期。教师 T1～T4 未运行。

同步 `0e057e2` 后重新构建：基础 60/60，W4 439 周期、IRQ 189。13 个 wk 全部完成且零泄漏，SSD 写突发 101 周期、IRQ 69，读突发 100、混合 104，disk_io 仍为 42。24 组混合与 20 组交叉的 T/R/W 均值分别为 438.75/234.878/41.32 和 524.65/290.574/55.275，包含其他分支的改动。

## 2026-12-31 · 组长复核

[窗口筛选与独立验证](docs/final/README.md) · [120 组结果](docs/final/io-review.csv)。原始记录位于各工作副本 log/io-review-500，保留本地。

## A1

2026-12-31，组长 A＋E，#42。以 4bf106d 为基线，只改变读缺页选盘。CLion MinGW 13.1 Debug 和 Dev-C++ GCC 4.9.2 均用 C++11。两套工具链均通过 tests/disk_queue.cpp 和 tools/accept.bat，W1～W3 为 60/60，公开 W4 均为 446 周期，平均周转 121.44，最大带权周转 16.65，参考 100/100，与基线一致。

### 压力对照

CLion 下两版分别运行相同 560 份输入。历史种子 810～819、930～969，独立复核种子 1100～1119。每个种子包含 tests/io_review.py 的 read、mix、write、disk、ssd、short，加上四页框读负载 tight 与设备锁混合负载 locks。tight 在 read 的首行使用 16384 字节内存，页置换和磁盘调度两项均取种子除以 2 的余数。通过条件包括进程全部完成、HAL 时钟和中断记账一致、无跳过和资源泄漏。

|输入|原版通过|A1 通过|共同通过|总周期均值（原版 → A1）|
|---|---:|---:|---:|---:|
|历史 400 组|397|400|397|357.76 → 345.16|
|新增 160 组|156|160|156|387.72 → 344.21|
|合计|553|560|553|366.21 → 344.89|

原版 tight959、962、966、1101、1104、1109、1119 均到达 20,000 周期上限。A1 全部完成。以 tight962 为例，完成进程从 1/10 变为 10/10，缺页从 5,462 次降为 48 次，总周期降至 495。调试器核对了 48 次选盘，8/10 和 9/11 时暂停分流，10/14 时恢复，12/16 恰好为 75% 时未触发限制。

共同通过的 553 组中，10 组更快、535 组持平、8 组变慢。平均周转均值 225.77 → 211.08，最大带权周转均值 35.070 → 35.126。最明显退化是 tight1115 的 426 → 535 周期。逐例核对，GC 和热节流没有变化。均值改善集中在少量高压样本，教师端 T1～T4 尚未复评。

原始输入、输出与对照表仅保存在组长本地独立验收目录 A1-独立验收-4bf106d。baseline 和 candidate 各自的 cases、raw 目录按同名文件配对。辅助运行记录独立留存，未混入个人半天附件。

## A2

2026-12-31，组长 A＋E，#42。以 b416f20（A1）为对照，比较待重试进程数限流与短进程收尾 I/O 有限提级的组合。CLion MinGW 13.1 Debug、Dev-C++ GCC 4.9.2 均通过磁盘队列测试和 tools/accept.bat。W1～W3 均为 60/60，W4 均为 446 周期、平均周转 121.44、最大带权 16.65，公开参考 100/100。仓库 tests 下 13 份 wk 在两版均完成，总周期逐例相同，泄漏和跳过为零。

### 同输入配对

使用 A1 的八类生成规则。原 560 组沿用已验证的 A1 结果。复查用种子 1400～1449，独立验证用未参与选参的 1600～1649。分别核对两版输入逐字节一致，完成数与创建、退出数一致，硬件时钟与中断记账相符。1,360 组均完成，均无泄漏和跳过。以下各列为 A1 → A2 的均值。

|批次|总周期|平均周转周期|最大带权周转倍数|变快 / 持平 / 变慢|
|---|---:|---:|---:|---:|
|原 560 组|347.579 → 343.791|213.366 → 210.944|35.203 → 34.934|70 / 455 / 35|
|复查 400 组|345.320 → 342.632|210.684 → 208.900|34.575 → 34.565|46 / 320 / 34|
|独立验证 400 组|345.560 → 342.220|212.605 → 210.116|35.647 → 35.404|48 / 328 / 24|
|全体|346.321 → 342.988|212.353 → 210.099|35.149 → 34.964|164 / 1103 / 93|

### 收益与限制

- A1 相比 4bf106d 变慢的 8 组在 A2 都比 A1 更快，6 组恢复到 4bf106d 水平或更好。tight943 为 382 → 431 → 418，mix955 为 396 → 418 → 398，仍未追平最初版本。tight1115 的缺页从 60 降至 33，总周期 535 → 414。
- ssd956 的 p9 在两版均于第 74 拍提交写请求，完成时刻 287 → 91，提交到完成耗时 213 → 17 拍，包含排队与设备服务。该用例的最大带权周转从 95.00 降至 44.62。short964 的最长等待主要在 CPU 就绪队列，最大带权周转仍为 79.50。
- 相比 A1，tight1608 的总周期 420 → 510，tight961 的最大带权周转 39.00 → 67.50。全部样本平均缺页 13.774 → 12.835。SSD 垃圾回收合计 1,741 → 1,741，在本批样本中逐例等于指定 SSD 写入数除以 6 向下取整。热节流合计 210 → 214。按每组 T/R/W 相对 A1 的改善率分别加权 40%、40%、20% 后取平均为 +0.531%，不能换算为教师隐藏用例分数。
- 证据保留在本地 A2-独立验收-b416f20 的 A2-1360组逐例对照.csv、regression.csv 及各批次 cases、raw 目录。调试跟踪位于 trace、trace2。所有辅助运行记录均在独立验收目录内，未并入个人附件。

## A3

2027-01-01，组长 A＋E，#42。基线为本地重新编译的 A2（86de905），对照 A3 工作区的内核、磁盘和磁盘队列测试。两版在各自目录运行，沿用教师硬件库、验收工具和原始入口。试验中产生的运行记录留在独立验收目录，未混入成员附件。

### 正确性

- CLion MinGW 13.1.0 Debug 编译两版，Dev-C++ GCC 4.9.2 另编 A3。磁盘单测通过，tools/accept.bat 基础自检均为 60/60。公开 W4 完成 18 个进程，T 为 446 周期，R 为 121.44 周期，W 为 16.65，公开参考分 100/100。教师端 T1～T4 未复评。
- tests 下 13 组专项负载两版全部通过，总周期逐例相同。irq_ssd_write_burst 的平均周转从 93.0 降至 89.5，寻道距离从 490 升至 570。两套工具链的 A3 在 W4、13 组专项和 8 个抽样上的指标一致。CLion 工程实际输出的程序在独立目录复核 W4、13 组专项和 4 个代表样本，结果一致。
- 队列单测覆盖双盘忙时的双向选择、不能连续提级、同磁道顺序和长等待保护。另用独立测试入口，在等名额、传输中、已换入等待重试三个阶段分别强制终止一个进程。5 个进程均完成退出记账，三次分别耗时 114、102、113 周期，零泄漏、零跳过。

### 分项对照

使用原 560 组输入。每组分别计算 T（总周期）、R（平均周转周期）、W（最大带权周转倍数）相对 A2 的降幅，按 40%、40%、20% 加权后取算术平均。正值表示本地综合改善。该值用于筛选策略，不能换算为教师评分。

|实验目录|相对 A2 的改动|本地加权变化|W4 总周期|
|---|---|---:|---:|
|look|机械盘 LOOK 加截止时间|−0.456%|446|
|fifo|SSD 分类、有限读优先|−0.192%|446|
|classed|SSD 分类、有限读优先加截止时间|−0.193%|446|
|ratio|SSD 分类中引入响应比|−0.193%|446|
|ect|直接按预计完成时间选盘|−2.052%|477|
|limit|按页框数限流，磁盘完成即释放|+0.066%|446|
|retry|按页框数限流，访存成功才释放|+1.130%|446|
|rollback|撤销读缺页分流和收尾优先|−7.543%|489|

复查 400 组（种子 1400～1449）时，动态限额加短任务优先为 +2.076%（chk0），增加受限选盘后为 +2.273%（chk3），把换入队首保护调为 96 周期后为 +2.368%（chk9）。再加 SSD 有限优先和 96 周期保护为 +2.754%（f96）。去掉 SSD 的时间保护为 +2.793%（f1），考虑到长请求等待风险，保留保护。

### 最终配对

历史 1,360 组复用 A2 的 hist、recheck、holdout。另留出种子 2300～2349，按同样八类生成 400 组，不参与选参。两版输入逐字节一致，每类共 220 组。所有样本均在 20,000 周期内完成，创建数、退出数、完成数和预期数一致，页框、锁、磁盘块泄漏和跳指令均为零。总周期与硬件时钟及四项周期和一致，中断计费与硬件记录一致。

|批次|总周期均值 A2 → A3|平均周转周期|最大带权周转均值|变快 / 持平 / 变慢|加权变化|
|---|---:|---:|---:|---:|---:|
|历史 1,360 组|342.99 → 334.57|210.10 → 200.61|34.96 → 33.64|622 / 410 / 328|+2.647%|
|独立 400 组|342.02 → 334.48|209.92 → 200.80|34.96 → 33.40|181 / 125 / 94|+2.716%|
|全体 1,760 组|342.768 → 334.551|210.059 → 200.656|34.964 → 33.585|803 / 535 / 422|+2.663%|

- 全体总周期、平均周转、最大带权周转均值和缺页次数依次下降 2.40%、4.48%、3.94%、5.56%，未达到 10%、10%、15%、15% 的原定目标。四页框读负载的平均周转下降 12.14%，缺页下降 14.80%。短作业混合负载的总周期仅下降 0.03%，锁负载三项均持平。
- 全部样本少用 14,461 周期，其中执行减少 1,258、访存停顿减少 1,563、中断减少 11,903、空闲增加 263。缺页合计 22,619 → 21,361，换出 290 → 237，热节流 287 → 255。SSD 垃圾回收逐例相同，合计 2,251 → 2,251，寻道总距离增加 2.99%。
- tight1608 总周期 510 → 382，缺页 45 → 27，中断 254 → 149，最大带权周转 45.43 → 31.00。独立样本 ssd2300 总周期 302 → 194，热节流 2 → 0。
- ssd942 总周期 208 → 303，多出的 95 周期由中断增加 25 和空闲增加 70 构成，热节流 0 → 1。short1604 总周期 459 → 440，但最大带权周转 36.00 → 91.50。两版 job2 均在第 39 拍从读盘阻塞转为就绪，退出时刻为第 76 和 187 拍。A3 下第 85 拍回到就绪队列，第 186 拍才重新运行。此例的额外等待发生在读盘之后。

### 单列边界压力测试

8 个进程分别执行 6 次随机访存和 2 次读盘。页框数取 1、2、3、4、5、8、9、16，磁盘数取 1 或 2，盘内策略为 SCAN 或 SSTF，配合 RR/MLFQ 与 LRU/CLOCK 四种配置，种子 3100～3103，共 128 组。A2 有 6 组达到 20,000 周期仍为 0/8，A3 在 621～724 周期内完成这 6 组，合计通过 128/128。frame1_1_0_0 的缺页从上限时的 3,310 次降到全部完成时的 44 次。仅统计双方都完成的 122 组，总周期均值 790.48 → 649.78，平均周转 690.16 → 535.71，缺页 65.57 → 39.53。边界样本未并入上表。

本地证据保存在 A3-独立验收-86de905。逐例表为 A2-A3逐例对照.csv 和 边界对照.csv。A2、A3、edge2、edge3 下的 cases 和 raw 按同名输入配对。A2、A3 下的 track-*.txt 记录代表用例的逐拍跟踪，A3/abort-test.txt 记录退出测试。bench.py、full.py、stats.py 保存构建、生成和统计方法。
