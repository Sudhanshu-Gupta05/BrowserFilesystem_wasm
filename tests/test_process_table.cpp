#include <gtest/gtest.h>
#include "../src/cpp/process/ProcessTable.hpp"

using namespace wfs;

class ProcTest : public ::testing::Test {
protected:
    ProcessTable pt;
};

TEST_F(ProcTest, SpawnAndMarkRunning) {
    auto pid = pt.spawn("test", kInvalidPid);
    EXPECT_GT(pid, 0u);
    EXPECT_EQ(pt.state_of(pid), ProcessState::created);
    pt.mark_running(pid);
    EXPECT_EQ(pt.state_of(pid), ProcessState::running);
}

TEST_F(ProcTest, NormalExit) {
    auto pid = pt.spawn("proc", kInvalidPid);
    pt.mark_running(pid);
    pt.on_worker_exit(pid, 0);
    EXPECT_EQ(pt.state_of(pid), ProcessState::zombie);
    auto code = pt.wait(pid);
    ASSERT_TRUE(code.has_value());
    EXPECT_EQ(*code, 0);
}

TEST_F(ProcTest, NonZeroExitCode) {
    auto pid = pt.spawn("proc", kInvalidPid);
    pt.mark_running(pid);
    pt.on_worker_exit(pid, 42);
    auto code = pt.wait(pid);
    ASSERT_TRUE(code.has_value());
    EXPECT_EQ(*code, 42);
}

TEST_F(ProcTest, WaitRunningProcess) {
    auto pid = pt.spawn("proc", kInvalidPid);
    pt.mark_running(pid);
    EXPECT_FALSE(pt.wait(pid).has_value());
}

TEST_F(ProcTest, Reap) {
    auto pid = pt.spawn("proc", kInvalidPid);
    pt.mark_running(pid);
    pt.on_worker_exit(pid, 0);
    pt.reap(pid);
    EXPECT_EQ(pt.state_of(pid), ProcessState::dead);
}

TEST_F(ProcTest, SigkillTerminatesImmediately) {
    auto pid = pt.spawn("proc", kInvalidPid);
    pt.mark_running(pid);
    pt.send_signal(pid, Signal::kill);
    EXPECT_EQ(pt.state_of(pid), ProcessState::zombie);
    auto code = pt.wait(pid);
    ASSERT_TRUE(code.has_value());
    EXPECT_LT(*code, 0);   // negative exit code = killed by signal
}

TEST_F(ProcTest, SigtermTransitionsToStopping) {
    auto pid = pt.spawn("proc", kInvalidPid);
    pt.mark_running(pid);
    pt.send_signal(pid, Signal::term);
    EXPECT_EQ(pt.state_of(pid), ProcessState::stopping);
}

TEST_F(ProcTest, SigstopAndCont) {
    auto pid = pt.spawn("proc", kInvalidPid);
    pt.mark_running(pid);
    pt.send_signal(pid, Signal::stop);
    EXPECT_EQ(pt.state_of(pid), ProcessState::stopped);
    pt.send_signal(pid, Signal::cont);
    EXPECT_EQ(pt.state_of(pid), ProcessState::running);
}

TEST_F(ProcTest, PendingSignalsDrainedOnCont) {
    auto pid = pt.spawn("proc", kInvalidPid);
    pt.mark_running(pid);
    pt.send_signal(pid, Signal::stop);

    bool fired = false;
    pt.set_handler(pid, Signal::usr1, [&](Signal) { fired = true; });
    pt.send_signal(pid, Signal::usr1);   // queued while stopped
    EXPECT_FALSE(fired);                    // not delivered yet

    pt.send_signal(pid, Signal::cont);   // resumes + drains queue
    EXPECT_TRUE(fired);
}

TEST_F(ProcTest, CustomHandler) {
    auto pid = pt.spawn("proc", kInvalidPid);
    pt.mark_running(pid);
    Signal received = Signal::hup;
    pt.set_handler(pid, Signal::usr2, [&](Signal s) { received = s; });
    pt.send_signal(pid, Signal::usr2);
    EXPECT_EQ(received, Signal::usr2);
}

TEST_F(ProcTest, IgnoreSignal) {
    auto pid = pt.spawn("proc", kInvalidPid);
    pt.mark_running(pid);
    pt.ignore_signal(pid, Signal::hup);
    pt.send_signal(pid, Signal::hup);
    // SIGHUP default is terminate — if ignored, process stays running
    EXPECT_EQ(pt.state_of(pid), ProcessState::running);
}

TEST_F(ProcTest, CannotCatchSigkill) {
    auto pid = pt.spawn("proc", kInvalidPid);
    pt.mark_running(pid);
    bool fired = false;
    bool ok = pt.set_handler(pid, Signal::kill, [&](Signal) { fired = true; });
    EXPECT_FALSE(ok);   // returns false for uncatchable signals
    pt.send_signal(pid, Signal::kill);
    EXPECT_FALSE(fired);
    EXPECT_EQ(pt.state_of(pid), ProcessState::zombie);
}

TEST_F(ProcTest, SigchldDeliveredToParent) {
    auto ppid = pt.spawn("parent", kInvalidPid);
    pt.mark_running(ppid);

    bool sigchld_fired = false;
    pt.set_handler(ppid, Signal::chld, [&](Signal) { sigchld_fired = true; });

    auto cpid = pt.spawn("child", ppid);
    pt.mark_running(cpid);
    pt.on_worker_exit(cpid, 0);

    EXPECT_TRUE(sigchld_fired);
}

TEST_F(ProcTest, List) {
    auto p1 = pt.spawn("alpha", kInvalidPid);
    auto p2 = pt.spawn("beta",  kInvalidPid);
    auto list = pt.list();
    ASSERT_EQ(list.size(), 2u);

    std::set<std::string> names;
    for (auto& s : list) names.insert(s.name);
    EXPECT_TRUE(names.count("alpha"));
    EXPECT_TRUE(names.count("beta"));
    (void)p1; (void)p2;
}

TEST_F(ProcTest, UnknownPidSignal) {
    EXPECT_FALSE(pt.send_signal(99999, Signal::term));
}
