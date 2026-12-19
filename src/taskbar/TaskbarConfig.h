#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace tools3000::taskbar {

enum class TaskbarMode {
    Normal = 0,
    Clear = 1,
    Blur = 2,
    Acrylic = 3,
    Opaque = 4,
};

enum class TaskbarState {
    Desktop = 0,
    VisibleWindow = 1,
    Maximized = 2,
    StartMenu = 3,
    TaskView = 4,
    BatterySaver = 5,
};

struct TaskbarStateRule {
    bool enabled = true;
    TaskbarMode mode = TaskbarMode::Normal;
    std::string color = "#00000000"; // #RRGGBBAA
    float blurRadius = 9.0f;         // 0.0 ~ 60.0 (scaled /3 for Win11 GaussianBlurEffect)
};

struct TaskbarConfig {
    bool showLine = false; // Win11 top taskbar hairline border
    TaskbarStateRule desktop{true, TaskbarMode::Clear, "#00000000", 9.0f};
    TaskbarStateRule visibleWindow{false, TaskbarMode::Blur, "#1E293B66", 12.0f};
    TaskbarStateRule maximized{true, TaskbarMode::Normal, "#000000CC", 9.0f};
    TaskbarStateRule startMenu{true, TaskbarMode::Normal, "#000000CC", 9.0f};
    TaskbarStateRule taskView{true, TaskbarMode::Normal, "#000000CC", 9.0f};
    TaskbarStateRule batterySaver{false, TaskbarMode::Opaque, "#111827FF", 0.0f};
};

struct TaskbarMonitorState {
    bool hasVisibleWindow = false;
    bool hasMaximizedWindow = false;
    bool startOrSearchOpen = false;
    bool taskViewOpen = false;
    bool batterySaverActive = false;
};

struct ResolvedTaskbarAppearance {
    TaskbarState state = TaskbarState::Desktop;
    TaskbarMode mode = TaskbarMode::Normal;
    std::uint32_t abgr = 0;
    float blurRadius = 9.0f;
    bool showLine = false;
};

const char* taskbarModeToString(TaskbarMode mode) noexcept;
TaskbarMode taskbarModeFromString(const std::string& text) noexcept;
const char* taskbarStateToString(TaskbarState state) noexcept;

/// Parse "#RRGGBBAA" or "#RRGGBB" into little-endian ABGR (Windows COLORREF / WinRT format).
bool parseHexColorRGBA(const std::string& hex, std::uint32_t& outAbgr) noexcept;
std::string formatHexColorRGBA(std::uint32_t abgr);

/// Normalize alpha/flags according to target mode (e.g., Clear -> alpha=0, Opaque -> alpha=255).
std::uint32_t normalizeAbgrForMode(TaskbarMode mode, std::uint32_t abgr, bool isWindows10) noexcept;

/// Resolve highest-priority enabled rule for a monitor's current state.
ResolvedTaskbarAppearance resolveTaskbarAppearance(
    const TaskbarConfig& config,
    const TaskbarMonitorState& state,
    bool isWindows10) noexcept;

TaskbarConfig loadTaskbarConfigFromJson(const nlohmann::json& j);
nlohmann::json serializeTaskbarConfigToJson(const TaskbarConfig& config);
TaskbarConfig mergeTaskbarConfigPatch(const TaskbarConfig& base, const nlohmann::json& patch);

} // namespace tools3000::taskbar
