#include <gtest/gtest.h>

#include "core/taskmanager/TaskManagerEngine.h"
#include "core/taskmanager/TaskManagerSystemOps.h"

#include <algorithm>

using tools3000::core::TaskHistoryPoint;
using tools3000::core::TaskManagerEngine;
using tools3000::core::TaskManagerSystemOps;

TEST(TaskManagerEngineTest, ComputeCpuPercentClampsAndNormalizes) {
    EXPECT_DOUBLE_EQ(TaskManagerEngine::computeCpuPercent(100, 100, 0, 8), 0.0);
    EXPECT_DOUBLE_EQ(TaskManagerEngine::computeCpuPercent(100, 100, 1000, 0), 0.0);

    // 4 logical cores, 1s wall (10,000,000 100ns), process used 1s total -> 25%
    EXPECT_NEAR(
        TaskManagerEngine::computeCpuPercent(4'000'000, 6'000'000, 10'000'000, 4),
        25.0,
        1e-6);

    // Overflow / spike clamps cleanly at 100%
    EXPECT_DOUBLE_EQ(
        TaskManagerEngine::computeCpuPercent(99'000'000, 99'000'000, 10'000'000, 4),
        100.0);
}

TEST(TaskManagerEngineTest, ComputeCoreUtilizationHandlesIdleAndBusy) {
    EXPECT_DOUBLE_EQ(TaskManagerEngine::computeCoreUtilization(0, 0, 0), 0.0);
    // KernelTime includes IdleTime: total = 1000 + 200 = 1200, idle = 900 -> busy = 300 -> 25%
    EXPECT_NEAR(TaskManagerEngine::computeCoreUtilization(900, 1000, 200), 25.0, 1e-6);
    EXPECT_DOUBLE_EQ(TaskManagerEngine::computeCoreUtilization(1500, 1000, 200), 0.0);
}

TEST(TaskManagerEngineTest, ClassifyProcessCategorySplitsAppsBackgroundAndWindows) {
    EXPECT_EQ(
        TaskManagerEngine::classifyProcessCategory(4, false, L"System", L"", L"C:\\Windows"),
        "windows");
    EXPECT_EQ(
        TaskManagerEngine::classifyProcessCategory(1024, true, L"code.exe", L"C:\\Program Files\\VSCode\\Code.exe", L"C:\\Windows"),
        "app");
    EXPECT_EQ(
        TaskManagerEngine::classifyProcessCategory(1024, true, L"explorer.exe", L"C:\\Windows\\explorer.exe", L"C:\\Windows"),
        "windows");
    EXPECT_EQ(
        TaskManagerEngine::classifyProcessCategory(2048, false, L"svchost.exe", L"C:\\Windows\\System32\\svchost.exe", L"C:\\Windows"),
        "windows");
    EXPECT_EQ(
        TaskManagerEngine::classifyProcessCategory(3000, false, L"node.exe", L"C:\\Program Files\\nodejs\\node.exe", L"C:\\Windows"),
        "background");
}

TEST(TaskManagerEngineTest, CollectDescendantPidsReturnsBottomUpOrderWithoutCycles) {
    const std::vector<std::pair<uint32_t, uint32_t>> edges = {
        {10, 1},
        {20, 10},
        {21, 10},
        {30, 20},
        {99, 99},  // self-cycle ignored
    };
    const auto order = TaskManagerEngine::collectDescendantPids(edges, {10});
    ASSERT_EQ(order.size(), 4u);
    // Leaf 30 must appear before parent 20, and root 10 must be last
    auto pos = [&](uint32_t pid) {
        return std::find(order.begin(), order.end(), pid) - order.begin();
    };
    EXPECT_LT(pos(30), pos(20));
    EXPECT_LT(pos(20), pos(10));
    EXPECT_LT(pos(21), pos(10));
}

TEST(TaskManagerEngineTest, TcpStateToStringMapsStandardStates) {
    EXPECT_EQ(TaskManagerEngine::tcpStateToString(2), "LISTEN");
    EXPECT_EQ(TaskManagerEngine::tcpStateToString(5), "ESTABLISHED");
    EXPECT_EQ(TaskManagerEngine::tcpStateToString(11), "TIME_WAIT");
    EXPECT_EQ(TaskManagerEngine::tcpStateToString(999), "UNKNOWN");
}

TEST(TaskManagerEngineTest, CollectSnapshotAndConnectionsSmoke) {
    auto& engine = TaskManagerEngine::instance();
    const auto snap = engine.collectSnapshot();
    EXPECT_GT(snap.timestampMs, 0u);
    EXPECT_GT(snap.performance.logicalCores, 0u);
    EXPECT_GT(snap.performance.memTotalBytes, 0u);
    EXPECT_FALSE(snap.processes.empty());

    const auto jsonSnap = TaskManagerEngine::snapshotToJson(snap);
    EXPECT_TRUE(jsonSnap.contains("performance"));
    EXPECT_TRUE(jsonSnap.contains("processes"));
    ASSERT_FALSE(jsonSnap["processes"].empty());
    EXPECT_TRUE(jsonSnap["processes"][0].contains("gpuPercent"));

    const auto conns = engine.collectConnections();
    const auto jsonConns = TaskManagerEngine::connectionsToJson(conns);
    EXPECT_TRUE(jsonConns.is_array());
}

TEST(TaskManagerEngineTest, DecodeStartupApprovedEnabledFollowsWindowsConvention) {
    const uint8_t enabled2[] = {0x02, 0x00, 0x00, 0x00};
    const uint8_t enabled6[] = {0x06, 0x00, 0x00, 0x00};
    const uint8_t disabled3[] = {0x03, 0x00, 0x00, 0x00};
    const uint8_t disabled7[] = {0x07, 0x00, 0x00, 0x00};
    EXPECT_TRUE(TaskManagerSystemOps::decodeStartupApprovedEnabled(enabled2, sizeof(enabled2)));
    EXPECT_TRUE(TaskManagerSystemOps::decodeStartupApprovedEnabled(enabled6, sizeof(enabled6)));
    EXPECT_FALSE(TaskManagerSystemOps::decodeStartupApprovedEnabled(disabled3, sizeof(disabled3)));
    EXPECT_FALSE(TaskManagerSystemOps::decodeStartupApprovedEnabled(disabled7, sizeof(disabled7)));
    EXPECT_TRUE(TaskManagerSystemOps::decodeStartupApprovedEnabled(nullptr, 0));
}

TEST(TaskManagerEngineTest, DownsampleHistoryPreservesCpuSpikes) {
    std::vector<TaskHistoryPoint> raw;
    for (int i = 0; i < 100; ++i) {
        TaskHistoryPoint pt;
        pt.epochMs = static_cast<uint64_t>(1000 + i * 5000);
        pt.cpuPct = (i == 42) ? 98.5 : 10.0;
        raw.push_back(pt);
    }
    const auto sampled = TaskManagerSystemOps::downsampleHistoryPoints(raw, 20);
    EXPECT_EQ(sampled.size(), 20u);
    const bool spikeKept = std::any_of(sampled.begin(), sampled.end(), [](const TaskHistoryPoint& p) {
        return p.cpuPct > 95.0;
    });
    EXPECT_TRUE(spikeKept);
}

TEST(TaskManagerEngineTest, SplitCommandLineForShellExecuteHandlesQuotedAndPlain) {
    const auto [exe1, args1] = TaskManagerSystemOps::splitCommandLineForShellExecute(
        L"\"C:\\Program Files\\App\\app.exe\" --flag 123");
    EXPECT_EQ(exe1, L"C:\\Program Files\\App\\app.exe");
    EXPECT_EQ(args1, L"--flag 123");

    const auto [exe2, args2] = TaskManagerSystemOps::splitCommandLineForShellExecute(L"cmd /k echo hi");
    EXPECT_EQ(exe2, L"cmd");
    EXPECT_EQ(args2, L"/k echo hi");

    const auto [exe3, args3] = TaskManagerSystemOps::splitCommandLineForShellExecute(L"  notepad  ");
    EXPECT_EQ(exe3, L"notepad");
    EXPECT_TRUE(args3.empty());
}

TEST(TaskManagerEngineTest, ServicesAndStartupSmoke) {
    auto& ops = TaskManagerSystemOps::instance();
    const auto svcs = ops.collectServices();
    EXPECT_FALSE(svcs.empty());
    const auto items = ops.collectStartupItems();
    EXPECT_TRUE(TaskManagerSystemOps::startupItemsToJson(items).is_array());
    (void)ops.isSystemTaskManagerReplaced();
}
