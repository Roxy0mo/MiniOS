#include "../dev/DeviceManager.h"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace minios;

class RecordingCallbacks : public IKernelCallbacks {
public:
    std::vector<int> blocked_pids;
    std::vector<ProcessState> blocked_states;
    std::vector<int> woken_pids;
    std::vector<bool> woke_boosts;

    virtual void OnProcessTerminated(int) {}
    virtual void OnProcessBlocked(int pid, ProcessState reason) {
        blocked_pids.push_back(pid);
        blocked_states.push_back(reason);
    }
    virtual void OnProcessWakeup(int pid, bool io_boost) {
        woken_pids.push_back(pid);
        woke_boosts.push_back(io_boost);
    }
    virtual void OnSwapInComplete(int, int, bool) {}
    virtual int GetCurrentTick() const { return 0; }
    virtual void OnHardwareIrqCycles(int) {}
};

static std::string snapshot(DeviceManager& manager) {
    std::ostringstream out;
    std::streambuf* old = std::cout.rdbuf(out.rdbuf());
    manager.PrintDeviceSnapshot();
    std::cout.rdbuf(old);
    return out.str();
}

static bool hasPid(const std::vector<int>& pids, int pid) {
    return std::find(pids.begin(), pids.end(), pid) != pids.end();
}

static void requirePidSequence(const std::vector<int>& actual,
                               const std::vector<int>& expected,
                               const char* label) {
    if (actual != expected) {
        std::cerr << "FAIL: " << label << "\n";
        assert(false);
    }
}

static void testSpoolingQueue() {
    RecordingCallbacks callbacks;
    DeviceManager manager(&callbacks);

    assert(manager.RequestDevice(2, 0, 2));
    assert(manager.RequestDevice(3, 0, 2));
    assert(manager.RequestDevice(4, 0, 2));
    assert(manager.RequestDevice(5, 0, 2));
    assert(!manager.RequestDevice(6, 0, 2));
    requirePidSequence(callbacks.blocked_pids, std::vector<int>{6}, "spool blocking");
    assert(callbacks.blocked_states.size() == 1 &&
           callbacks.blocked_states[0] == STATE_BLOCKED_DEV);
    assert(snapshot(manager).find("ActivePID=2 Rem=2 Spool=3 Wait=1") != std::string::npos);

    manager.StepDevices();
    assert(snapshot(manager).find("ActivePID=2 Rem=1 Spool=3 Wait=1") != std::string::npos);
    manager.StepDevices();
    assert(snapshot(manager).find("ActivePID=3 Rem=2 Spool=3 Wait=0") != std::string::npos);
    requirePidSequence(callbacks.woken_pids, std::vector<int>{6}, "spool promotion wakeup");
    assert(callbacks.woke_boosts[0]);

    for (int round = 0; round < 4; ++round) {
        manager.StepDevices();
        manager.StepDevices();
    }
    assert(snapshot(manager).find("ActivePID=-1 Rem=0 Spool=0 Wait=0") != std::string::npos);
    assert(!manager.HasActiveDevices());
    requirePidSequence(callbacks.woken_pids, std::vector<int>{6}, "spooled owners stay non-blocking");
}

static void testExclusiveQueue() {
    RecordingCallbacks callbacks;
    DeviceManager manager(&callbacks);

    assert(!manager.RequestDevice(2, 1, 1));
    assert(!manager.RequestDevice(3, 1, 2));
    assert(!manager.RequestDevice(4, 1, 1));
    requirePidSequence(callbacks.blocked_pids, std::vector<int>{2, 3, 4}, "exclusive blocking");

    manager.StepDevices();
    assert(snapshot(manager).find("ActivePID=3 Rem=2 Spool=0 Wait=1") != std::string::npos);
    requirePidSequence(callbacks.woken_pids, std::vector<int>{2}, "exclusive first completion");

    manager.StepDevices();
    assert(snapshot(manager).find("ActivePID=3 Rem=1 Spool=0 Wait=1") != std::string::npos);
    manager.StepDevices();
    assert(snapshot(manager).find("ActivePID=4 Rem=1 Spool=0 Wait=0") != std::string::npos);
    requirePidSequence(callbacks.woken_pids, std::vector<int>{2, 3}, "exclusive FIFO handoff");

    manager.StepDevices();
    requirePidSequence(callbacks.woken_pids, std::vector<int>{2, 3, 4}, "exclusive final completion");
    assert(!manager.HasActiveDevices());
}

static void testMutexQueue() {
    RecordingCallbacks callbacks;
    DeviceManager manager(&callbacks);

    assert(manager.AcquireResource(2, 0));
    assert(manager.AcquireResource(2, 0));
    assert(!manager.AcquireResource(3, 0));
    assert(!manager.AcquireResource(4, 0));
    assert(!manager.AcquireResource(3, 0));
    requirePidSequence(callbacks.blocked_pids, std::vector<int>{3, 4}, "mutex waiter deduplication");
    assert(manager.CountHeldLocks() == 1);
    assert(!manager.AcquireResource(2, DeviceManager::MAX_RESOURCES));

    assert(!manager.ReleaseResource(3, 0));
    assert(manager.ReleaseResource(2, 0));
    requirePidSequence(callbacks.woken_pids, std::vector<int>{3}, "mutex FIFO handoff");
    assert(manager.CountHeldLocks() == 1);
    assert(!manager.ReleaseResource(2, 0));

    assert(manager.ReleaseResource(3, 0));
    requirePidSequence(callbacks.woken_pids, std::vector<int>{3, 4}, "mutex second handoff");
    assert(manager.ReleaseResource(4, 0));
    assert(manager.CountHeldLocks() == 0);
}

static void testDeadlockDetectionAndRecovery() {
    RecordingCallbacks callbacks;
    DeviceManager manager(&callbacks);

    assert(manager.AcquireResource(2, 0));
    assert(manager.AcquireResource(3, 1));
    assert(!manager.AcquireResource(2, 1));
    assert(!manager.AcquireResource(3, 0));

    std::vector<int> cycle;
    assert(manager.DetectDeadlock(cycle));
    assert(hasPid(cycle, 2) && hasPid(cycle, 3));

    manager.ReleaseAllForProcess(2);
    requirePidSequence(callbacks.woken_pids, std::vector<int>{3}, "deadlock victim lock handoff");
    assert(manager.CountHeldLocks() == 2);
    assert(!manager.DetectDeadlock(cycle));
    assert(cycle.empty());

    manager.ReleaseAllForProcess(2);
    requirePidSequence(callbacks.woken_pids, std::vector<int>{3}, "release cleanup idempotence");
    manager.ReleaseAllForProcess(3);
    assert(manager.CountHeldLocks() == 0);

    RecordingCallbacks acyclic_callbacks;
    DeviceManager acyclic(&acyclic_callbacks);
    assert(acyclic.AcquireResource(2, 0));
    assert(!acyclic.AcquireResource(3, 0));
    assert(!acyclic.DetectDeadlock(cycle));
    assert(cycle.empty());
}

static void testProcessExitCleanup() {
    RecordingCallbacks exclusive_callbacks;
    DeviceManager exclusive(&exclusive_callbacks);
    assert(!exclusive.RequestDevice(2, 1, 1));
    assert(!exclusive.RequestDevice(3, 1, 1));
    exclusive.ReleaseAllForProcess(2);
    assert(exclusive_callbacks.woken_pids.empty());
    assert(snapshot(exclusive).find("ActivePID=3 Rem=1 Spool=0 Wait=0") != std::string::npos);
    exclusive.StepDevices();
    requirePidSequence(exclusive_callbacks.woken_pids, std::vector<int>{3}, "exclusive owner cleanup");
    exclusive.ReleaseAllForProcess(2);
    requirePidSequence(exclusive_callbacks.woken_pids, std::vector<int>{3}, "exclusive cleanup idempotence");

    RecordingCallbacks spool_callbacks;
    DeviceManager spool(&spool_callbacks);
    assert(spool.RequestDevice(2, 0, 5));
    assert(spool.RequestDevice(3, 0, 2));
    assert(spool.RequestDevice(4, 0, 2));
    assert(spool.RequestDevice(5, 0, 2));
    assert(!spool.RequestDevice(6, 0, 2));
    assert(!spool.RequestDevice(7, 0, 2));

    spool.ReleaseAllForProcess(2);
    requirePidSequence(spool_callbacks.woken_pids, std::vector<int>{6}, "spool active owner cleanup");
    assert(snapshot(spool).find("ActivePID=3 Rem=2 Spool=3 Wait=1") != std::string::npos);
    assert(!hasPid(spool_callbacks.woken_pids, 2));

    spool.ReleaseAllForProcess(6);
    requirePidSequence(spool_callbacks.woken_pids, std::vector<int>{6, 7}, "spool buffered cleanup refill");
    assert(snapshot(spool).find("ActivePID=3 Rem=2 Spool=3 Wait=0") != std::string::npos);
    spool.ReleaseAllForProcess(6);
    requirePidSequence(spool_callbacks.woken_pids, std::vector<int>{6, 7}, "spool cleanup idempotence");
}

static void testIrqWindowPolicy() {
    // D1 hand example: completions at 10, 12, 13 and 15 open at tick 16.
    {
        IrqWindowPolicy policy;
        assert(policy.decide(0, false) == 0);

        assert(policy.decide(10, true) == 0);
        policy.observe(10, 1);
        assert(policy.decide(11, true) == 0);
        policy.observe(11, 0);
        assert(policy.decide(12, true) == 0);
        policy.observe(12, 1);
        assert(policy.decide(13, true) == 0);
        policy.observe(13, 1);
        assert(policy.decide(14, true) == 0);
        policy.observe(14, 0);
        assert(policy.decide(15, true) == 0);
        policy.observe(15, 1);
        assert(policy.decide(16, true) == 4);
        policy.observe(16, 1);

        for (int tick = 17; tick <= 47; ++tick) {
            assert(policy.decide(tick, false) == 4);
            policy.observe(tick, 0);
        }
        assert(policy.decide(48, false) == 0);
        policy.observe(48, 0);
    }

    // Two completions in one tick have gap 0 and can complete a burst.
    {
        IrqWindowPolicy policy;
        assert(policy.decide(0, true) == 0);
        policy.observe(0, 2);
        assert(policy.decide(1, true) == 0);
        policy.observe(1, 2);
        assert(policy.decide(2, true) == 4);
    }

    // An idle tick cancels a pending open request.
    {
        IrqWindowPolicy policy;
        assert(policy.decide(0, true) == 0);
        policy.observe(0, 4);
        assert(policy.decide(1, false) == 0);
        assert(policy.decide(2, true) == 0);
    }

    // A gap greater than 2 resets the streak; quiet time starts at the last busy tick.
    {
        IrqWindowPolicy policy;
        assert(policy.decide(0, true) == 0);
        policy.observe(0, 1);
        assert(policy.decide(1, true) == 0);
        policy.observe(1, 1);
        assert(policy.decide(2, true) == 0);
        policy.observe(2, 1);
        assert(policy.decide(5, true) == 0);
        policy.observe(5, 1);
        assert(policy.decide(6, true) == 0);
        policy.observe(6, 1);
        assert(policy.decide(7, true) == 0);
        policy.observe(7, 1);
        assert(policy.decide(8, true) == 0);
        policy.observe(8, 1);
        assert(policy.decide(9, true) == 4);
        assert(policy.decide(20, true) == 4);
        assert(policy.decide(51, false) == 4);
        assert(policy.decide(52, false) == 0);
    }

    // Open windows ignore completions; a close clears any old burst state.
    {
        IrqWindowPolicy policy;
        assert(policy.decide(0, true) == 0);
        policy.observe(0, 4);
        assert(policy.decide(1, true) == 4);
        policy.observe(2, 100);
        assert(policy.decide(32, false) == 4);
        assert(policy.decide(33, false) == 0);

        assert(policy.decide(34, true) == 0);
        policy.observe(34, 1);
        assert(policy.decide(35, true) == 0);
        policy.observe(35, 1);
        assert(policy.decide(36, true) == 0);
        policy.observe(36, 1);
        assert(policy.decide(37, true) == 0);
        policy.observe(37, 1);
        assert(policy.decide(38, true) == 4);
    }
}

int main() {
    testSpoolingQueue();
    testExclusiveQueue();
    testMutexQueue();
    testDeadlockDetectionAndRecovery();
    testProcessExitCleanup();
    testIrqWindowPolicy();
    std::cout << "PASS: device manager spooling, exclusive, mutex, deadlock, cleanup, irq policy\n";
    return 0;
}
