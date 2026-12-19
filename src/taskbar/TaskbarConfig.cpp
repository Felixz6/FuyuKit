#include "taskbar/TaskbarConfig.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace tools3000::taskbar {

namespace {

int hexDigit(char ch) noexcept {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

bool parseByte(char hi, char lo, std::uint8_t& out) noexcept {
    const int h = hexDigit(hi);
    const int l = hexDigit(lo);
    if (h < 0 || l < 0) return false;
    out = static_cast<std::uint8_t>((h << 4) | l);
    return true;
}

float clampBlurRadius(float value) noexcept {
    if (!std::isfinite(value)) return 9.0f;
    return std::clamp(value, 0.0f, 60.0f);
}

void applyRuleJson(TaskbarStateRule& rule, const nlohmann::json& obj, bool forceEnabled) {
    if (!obj.is_object()) return;
    if (!forceEnabled && obj.contains("enabled") && obj["enabled"].is_boolean()) {
        rule.enabled = obj["enabled"].get<bool>();
    }
    if (forceEnabled) {
        rule.enabled = true;
    }
    if (obj.contains("mode") && obj["mode"].is_string()) {
        rule.mode = taskbarModeFromString(obj["mode"].get<std::string>());
    }
    if (obj.contains("color") && obj["color"].is_string()) {
        const std::string raw = obj["color"].get<std::string>();
        std::uint32_t abgr = 0;
        if (parseHexColorRGBA(raw, abgr)) {
            rule.color = formatHexColorRGBA(abgr);
        }
    }
    if (obj.contains("blurRadius") && obj["blurRadius"].is_number()) {
        rule.blurRadius = clampBlurRadius(obj["blurRadius"].get<float>());
    }
}

nlohmann::json serializeRule(const TaskbarStateRule& rule) {
    return nlohmann::json{
        {"enabled", rule.enabled},
        {"mode", taskbarModeToString(rule.mode)},
        {"color", rule.color},
        {"blurRadius", rule.blurRadius},
    };
}

} // namespace

const char* taskbarModeToString(TaskbarMode mode) noexcept {
    switch (mode) {
    case TaskbarMode::Normal:  return "normal";
    case TaskbarMode::Clear:   return "clear";
    case TaskbarMode::Blur:    return "blur";
    case TaskbarMode::Acrylic: return "acrylic";
    case TaskbarMode::Opaque:  return "opaque";
    default:                   return "normal";
    }
}

TaskbarMode taskbarModeFromString(const std::string& text) noexcept {
    std::string lower;
    lower.reserve(text.size());
    for (const unsigned char ch : text) {
        lower.push_back(static_cast<char>(std::tolower(ch)));
    }
    if (lower == "clear")   return TaskbarMode::Clear;
    if (lower == "blur")    return TaskbarMode::Blur;
    if (lower == "acrylic") return TaskbarMode::Acrylic;
    if (lower == "opaque")  return TaskbarMode::Opaque;
    return TaskbarMode::Normal;
}

const char* taskbarStateToString(TaskbarState state) noexcept {
    switch (state) {
    case TaskbarState::Desktop:       return "desktop";
    case TaskbarState::VisibleWindow: return "visibleWindow";
    case TaskbarState::Maximized:     return "maximized";
    case TaskbarState::StartMenu:     return "startMenu";
    case TaskbarState::TaskView:      return "taskView";
    case TaskbarState::BatterySaver:  return "batterySaver";
    default:                          return "desktop";
    }
}

bool parseHexColorRGBA(const std::string& hex, std::uint32_t& outAbgr) noexcept {
    std::string_view sv(hex);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    if (!sv.empty() && sv.front() == '#') {
        sv.remove_prefix(1);
    }
    if (sv.size() != 6 && sv.size() != 8) {
        return false;
    }

    std::uint8_t r = 0, g = 0, b = 0, a = 0xFF;
    if (!parseByte(sv[0], sv[1], r) ||
        !parseByte(sv[2], sv[3], g) ||
        !parseByte(sv[4], sv[5], b)) {
        return false;
    }
    if (sv.size() == 8 && !parseByte(sv[6], sv[7], a)) {
        return false;
    }

    outAbgr = (static_cast<std::uint32_t>(a) << 24) |
              (static_cast<std::uint32_t>(b) << 16) |
              (static_cast<std::uint32_t>(g) << 8) |
              static_cast<std::uint32_t>(r);
    return true;
}

std::string formatHexColorRGBA(std::uint32_t abgr) {
    const unsigned r = abgr & 0xFFu;
    const unsigned g = (abgr >> 8) & 0xFFu;
    const unsigned b = (abgr >> 16) & 0xFFu;
    const unsigned a = (abgr >> 24) & 0xFFu;
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X%02X", r, g, b, a);
    return std::string(buf);
}

std::uint32_t normalizeAbgrForMode(TaskbarMode mode, std::uint32_t abgr, bool isWindows10) noexcept {
    switch (mode) {
    case TaskbarMode::Clear:
        return abgr & 0x00FFFFFFu; // Alpha 0
    case TaskbarMode::Opaque:
        return abgr | 0xFF000000u; // Alpha 255
    case TaskbarMode::Acrylic:
        if (isWindows10 && ((abgr >> 24) == 0)) {
            return abgr | 0x01000000u; // Win10 Acrylic rejects 0 alpha
        }
        return abgr;
    case TaskbarMode::Blur:
    case TaskbarMode::Normal:
    default:
        return abgr;
    }
}

ResolvedTaskbarAppearance resolveTaskbarAppearance(
    const TaskbarConfig& config,
    const TaskbarMonitorState& state,
    bool isWindows10) noexcept {
    TaskbarState selectedState = TaskbarState::Desktop;
    const TaskbarStateRule* rule = &config.desktop;

    if (config.batterySaver.enabled && state.batterySaverActive) {
        selectedState = TaskbarState::BatterySaver;
        rule = &config.batterySaver;
    } else if (config.taskView.enabled && state.taskViewOpen) {
        selectedState = TaskbarState::TaskView;
        rule = &config.taskView;
    } else if (config.startMenu.enabled && state.startOrSearchOpen) {
        selectedState = TaskbarState::StartMenu;
        rule = &config.startMenu;
    } else if (config.maximized.enabled && state.hasMaximizedWindow) {
        selectedState = TaskbarState::Maximized;
        rule = &config.maximized;
    } else if (config.visibleWindow.enabled && state.hasVisibleWindow) {
        selectedState = TaskbarState::VisibleWindow;
        rule = &config.visibleWindow;
    }

    std::uint32_t abgr = 0;
    if (!parseHexColorRGBA(rule->color, abgr)) {
        abgr = 0;
    }
    abgr = normalizeAbgrForMode(rule->mode, abgr, isWindows10);

    return ResolvedTaskbarAppearance{
        selectedState,
        rule->mode,
        abgr,
        clampBlurRadius(rule->blurRadius),
        config.showLine,
    };
}

TaskbarConfig loadTaskbarConfigFromJson(const nlohmann::json& j) {
    TaskbarConfig cfg;
    if (!j.is_object()) return cfg;
    return mergeTaskbarConfigPatch(cfg, j);
}

nlohmann::json serializeTaskbarConfigToJson(const TaskbarConfig& config) {
    return nlohmann::json{
        {"showLine", config.showLine},
        {"desktop", serializeRule(config.desktop)},
        {"visibleWindow", serializeRule(config.visibleWindow)},
        {"maximized", serializeRule(config.maximized)},
        {"startMenu", serializeRule(config.startMenu)},
        {"taskView", serializeRule(config.taskView)},
        {"batterySaver", serializeRule(config.batterySaver)},
    };
}

TaskbarConfig mergeTaskbarConfigPatch(const TaskbarConfig& base, const nlohmann::json& patch) {
    TaskbarConfig cfg = base;
    if (!patch.is_object()) return cfg;

    if (patch.contains("showLine") && patch["showLine"].is_boolean()) {
        cfg.showLine = patch["showLine"].get<bool>();
    }
    if (patch.contains("desktop"))       applyRuleJson(cfg.desktop, patch["desktop"], true);
    if (patch.contains("visibleWindow")) applyRuleJson(cfg.visibleWindow, patch["visibleWindow"], false);
    if (patch.contains("maximized"))     applyRuleJson(cfg.maximized, patch["maximized"], false);
    if (patch.contains("startMenu"))     applyRuleJson(cfg.startMenu, patch["startMenu"], false);
    if (patch.contains("taskView"))      applyRuleJson(cfg.taskView, patch["taskView"], false);
    if (patch.contains("batterySaver"))  applyRuleJson(cfg.batterySaver, patch["batterySaver"], false);
    return cfg;
}

} // namespace tools3000::taskbar
