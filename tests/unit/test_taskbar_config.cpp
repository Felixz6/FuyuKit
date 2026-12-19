// Unit tests for FuyuKit Taskbar Beautifier config, color normalization, and state priority.
#include <gtest/gtest.h>

#include "taskbar/TaskbarConfig.h"
#include "core/plugin/PluginManifest.h"

#include <filesystem>

using namespace tools3000::taskbar;

TEST(TaskbarConfigTest, ParsesAndFormatsRgbaHexColors) {
    std::uint32_t abgr = 0;
    EXPECT_TRUE(parseHexColorRGBA("#11223344", abgr));
    EXPECT_EQ(abgr, 0x44332211u);
    EXPECT_EQ(formatHexColorRGBA(abgr), "#11223344");

    EXPECT_TRUE(parseHexColorRGBA("aabbcc", abgr));
    EXPECT_EQ(abgr, 0xFFCCBBAAu);
    EXPECT_EQ(formatHexColorRGBA(abgr), "#AABBCCFF");

    EXPECT_FALSE(parseHexColorRGBA("#12345", abgr));
    EXPECT_FALSE(parseHexColorRGBA("#GGGGGGGG", abgr));
    EXPECT_FALSE(parseHexColorRGBA("", abgr));
}

TEST(TaskbarConfigTest, NormalizesAlphaPerModeAndOs) {
    EXPECT_EQ(normalizeAbgrForMode(TaskbarMode::Clear, 0xFF332211u, false), 0x00332211u);
    EXPECT_EQ(normalizeAbgrForMode(TaskbarMode::Opaque, 0x10332211u, false), 0xFF332211u);
    EXPECT_EQ(normalizeAbgrForMode(TaskbarMode::Acrylic, 0x00332211u, true), 0x01332211u);
    EXPECT_EQ(normalizeAbgrForMode(TaskbarMode::Acrylic, 0x00332211u, false), 0x00332211u);
    EXPECT_EQ(normalizeAbgrForMode(TaskbarMode::Blur, 0x66332211u, false), 0x66332211u);
}

TEST(TaskbarConfigTest, ResolvesStatePriorityStrictly) {
    TaskbarConfig cfg;
    cfg.showLine = true;
    cfg.visibleWindow.enabled = true;
    cfg.visibleWindow.mode = TaskbarMode::Blur;
    cfg.maximized.enabled = true;
    cfg.maximized.mode = TaskbarMode::Acrylic;
    cfg.startMenu.enabled = true;
    cfg.startMenu.mode = TaskbarMode::Opaque;
    cfg.taskView.enabled = true;
    cfg.taskView.mode = TaskbarMode::Normal;
    cfg.batterySaver.enabled = true;
    cfg.batterySaver.mode = TaskbarMode::Opaque;

    TaskbarMonitorState st{};
    EXPECT_EQ(resolveTaskbarAppearance(cfg, st, false).state, TaskbarState::Desktop);
    EXPECT_EQ(resolveTaskbarAppearance(cfg, st, false).mode, TaskbarMode::Clear);
    EXPECT_TRUE(resolveTaskbarAppearance(cfg, st, false).showLine);

    st.hasVisibleWindow = true;
    EXPECT_EQ(resolveTaskbarAppearance(cfg, st, false).state, TaskbarState::VisibleWindow);

    st.hasMaximizedWindow = true;
    EXPECT_EQ(resolveTaskbarAppearance(cfg, st, false).state, TaskbarState::Maximized);

    st.startOrSearchOpen = true;
    EXPECT_EQ(resolveTaskbarAppearance(cfg, st, false).state, TaskbarState::StartMenu);

    st.taskViewOpen = true;
    EXPECT_EQ(resolveTaskbarAppearance(cfg, st, false).state, TaskbarState::TaskView);

    st.batterySaverActive = true;
    EXPECT_EQ(resolveTaskbarAppearance(cfg, st, false).state, TaskbarState::BatterySaver);
}

TEST(TaskbarConfigTest, RoundTripsJsonAndClampsInvalidValues) {
    TaskbarConfig base;
    nlohmann::json patch = {
        {"showLine", true},
        {"desktop", {{"enabled", false}, {"mode", "acrylic"}, {"color", "#0ea5e980"}, {"blurRadius", 120.0}}},
        {"visibleWindow", {{"enabled", true}, {"mode", "blur"}, {"color", "not-a-color"}, {"blurRadius", -5.0}}},
    };
    const TaskbarConfig merged = mergeTaskbarConfigPatch(base, patch);
    EXPECT_TRUE(merged.showLine);
    // Desktop rule can never be disabled.
    EXPECT_TRUE(merged.desktop.enabled);
    EXPECT_EQ(merged.desktop.mode, TaskbarMode::Acrylic);
    EXPECT_EQ(merged.desktop.color, "#0EA5E980");
    EXPECT_FLOAT_EQ(merged.desktop.blurRadius, 60.0f);

    EXPECT_TRUE(merged.visibleWindow.enabled);
    EXPECT_EQ(merged.visibleWindow.mode, TaskbarMode::Blur);
    EXPECT_EQ(merged.visibleWindow.color, base.visibleWindow.color);
    EXPECT_FLOAT_EQ(merged.visibleWindow.blurRadius, 0.0f);

    const auto roundTrip = loadTaskbarConfigFromJson(serializeTaskbarConfigToJson(merged));
    EXPECT_EQ(roundTrip.desktop.color, "#0EA5E980");
    EXPECT_EQ(roundTrip.showLine, true);
}

TEST(TaskbarConfigTest, ValidatesDeployedPluginManifest) {
    const auto exeDir = []() -> std::filesystem::path {
        wchar_t buf[MAX_PATH]{};
        const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
        return len > 0 ? std::filesystem::path(buf, buf + len).parent_path() : std::filesystem::path();
    }();
    const auto candidateA = exeDir / "plugins" / "Plugin_Taskbar.plugin.json";
    const auto candidateB = exeDir.parent_path() / "plugins" / exeDir.filename() / "Plugin_Taskbar.plugin.json";
    const auto manifestPath = std::filesystem::exists(candidateA) ? candidateA : candidateB;
    ASSERT_TRUE(std::filesystem::exists(manifestPath)) << manifestPath.string();

    const auto result = tools3000::core::loadPluginManifest(manifestPath, "taskbar", "1.6.30");
    EXPECT_TRUE(static_cast<bool>(result)) << result.error;
    EXPECT_EQ(result.manifest.id, "taskbar");
    EXPECT_EQ(result.manifest.abiVersion, tools3000::core::CurrentPluginAbiVersion);
}
