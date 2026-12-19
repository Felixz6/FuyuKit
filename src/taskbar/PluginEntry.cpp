#include "core/Tools3000Version.h"
#include "core/config/ConfigManager.h"
#include "core/ipc/MessageBridge.h"
#include "core/logger/Logger.h"
#include "core/plugin/IPlugin.h"
#include "core/utils/WinUtils.h"
#include "taskbar/TaskbarConfig.h"
#include "taskbar/TaskbarController.h"

#include <nlohmann/json.hpp>

namespace tools3000::taskbar {

namespace {

using json = nlohmann::json;

json snapshotToJson(const TaskbarStatusSnapshot& snap) {
    return json{
        {"running", snap.running},
        {"isWindows11", snap.isWindows11},
        {"attached", snap.attached},
        {"backend", snap.backend},
        {"osBuild", snap.osBuild},
        {"monitorCount", snap.monitorCount},
        {"activeState", snap.activeState},
        {"activeMode", snap.activeMode},
        {"conflicts", snap.conflicts},
        {"lastErrorHr", snap.lastErrorHr},
        {"lastError", snap.lastError},
        {"config", serializeTaskbarConfigToJson(snap.config)},
    };
}

TaskbarConfig readConfigFromStore() {
    auto& cfg = tools3000::core::ConfigManager::instance();
    if (cfg.has("/taskbar")) {
        return loadTaskbarConfigFromJson(cfg.get<json>("/taskbar", json::object()));
    }
    return TaskbarConfig{};
}

void writeConfigToStore(const TaskbarConfig& config) {
    json patch;
    patch["taskbar"] = serializeTaskbarConfigToJson(config);
    tools3000::core::ConfigManager::instance().mergePatch(patch, "/taskbar");
}

} // namespace

class TaskbarPlugin final : public tools3000::core::IPlugin {
public:
    const char* getName() const override { return "Taskbar Beautifier"; }
    const char* getVersion() const override { return tools3000::version::string(); }

    bool initialize() override {
        LOG_INFO("Taskbar Beautifier plugin initializing");
        const TaskbarConfig config = readConfigFromStore();
        TaskbarController::instance().setStateChangedCallback([](const TaskbarStatusSnapshot& snap) {
            tools3000::core::MessageBridge::instance().pushEvent("taskbar:stateChanged", snapshotToJson(snap));
        });
        TaskbarController::instance().start(config);
        registerIpcHandlers();
        return true;
    }

    void shutdown() override {
        LOG_INFO("Taskbar Beautifier plugin shutting down");
        TaskbarController::instance().setStateChangedCallback(nullptr);
        tools3000::core::MessageBridge::instance().unregisterHandlersByPrefix("taskbar.");
        TaskbarController::instance().stop();
        tools3000::core::WinUtils::trimWorkingSet();
    }

private:
    void registerIpcHandlers() {
        auto& bridge = tools3000::core::MessageBridge::instance();

        bridge.registerHandler("taskbar.getState", [](const json&) -> json {
            return snapshotToJson(TaskbarController::instance().getSnapshot());
        });

        bridge.registerHandler("taskbar.updateConfig", [](const json& params) -> json {
            const TaskbarConfig current = readConfigFromStore();
            const TaskbarConfig next = mergeTaskbarConfigPatch(current, params);
            writeConfigToStore(next);
            TaskbarController::instance().updateConfig(next);
            const auto snap = TaskbarController::instance().getSnapshot();
            tools3000::core::MessageBridge::instance().pushEvent("taskbar:stateChanged", snapshotToJson(snap));
            return snapshotToJson(snap);
        });

        bridge.registerHandler("taskbar.restore", [](const json&) -> json {
            TaskbarController::instance().restoreDefault();
            return json{{"ok", true}};
        });

        bridge.registerHandler("taskbar.reattach", [](const json&) -> json {
            TaskbarController::instance().requestReattach();
            const auto snap = TaskbarController::instance().getSnapshot();
            return snapshotToJson(snap);
        });
    }
};

} // namespace tools3000::taskbar

extern "C" __declspec(dllexport) tools3000::core::IPlugin* CreatePlugin() {
    return new tools3000::taskbar::TaskbarPlugin();
}

extern "C" __declspec(dllexport) std::uint32_t GetPluginAbiVersion() {
    return tools3000::core::CurrentPluginAbiVersion;
}
