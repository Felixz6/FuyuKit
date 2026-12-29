#include "core/Tools3000Version.h"
#include "core/events/EventBus.h"
#include "core/ipc/MessageBridge.h"
#include "core/logger/Logger.h"
#include "core/plugin/IPlugin.h"
#include "core/utils/WinUtils.h"
#include "downloader/DownloaderBridge.h"

#include <shellapi.h>
#include <windows.h>

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

namespace tools3000::downloader {

namespace {

using json = nlohmann::json;

bool isSafeHttpUrl(const std::string& url) {
    return url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0;
}

json unwrapEngineResult(const json& resp) {
    if (resp.is_object() && resp.value("ok", false)) {
        return resp.contains("data") ? resp["data"] : json::object();
    }
    return json{
        {"ok", false},
        {"error", resp.is_object() ? resp.value("error", "downloader error") : "downloader error"}
    };
}

} // namespace

class DownloaderPlugin final : public tools3000::core::IPlugin {
public:
    const char* getName() const override { return "Downloader"; }
    const char* getVersion() const override { return tools3000::version::string(); }

    bool initialize() override {
        LOG_INFO("Downloader Plugin initializing");

        const bool ok = DownloaderBridge::instance().initialize(
            [](const std::string& eventName, const std::string& payloadJson) {
                json payload = json::object();
                try {
                    payload = json::parse(payloadJson);
                } catch (...) {
                    payload = json::object();
                }

                tools3000::core::MessageBridge::instance().pushEvent(eventName, payload);
            });

        if (!ok) {
            LOG_WARN("Downloader Plugin initialized in degraded mode (FuyuKit_Downloader.dll unavailable)");
        }

        registerIpcHandlers();
        return true;
    }

    void shutdown() override {
        LOG_INFO("Downloader Plugin shutting down");
        tools3000::core::MessageBridge::instance().unregisterHandlersByPrefix("downloader.");
        DownloaderBridge::instance().shutdown();
        tools3000::core::WinUtils::trimWorkingSet();
    }

private:
    void registerIpcHandlers() {
        auto& bridge = tools3000::core::MessageBridge::instance();

        bridge.registerHandler("downloader.getState", [](const json&) -> json {
            return unwrapEngineResult(DownloaderBridge::instance().invoke("getState"));
        });

        bridge.registerHandler("downloader.add", [](const json& params) -> json {
            return DownloaderBridge::instance().invoke("add", params);
        });

        bridge.registerHandler("downloader.confirmHandoff", [](const json& params) -> json {
            return DownloaderBridge::instance().invoke("confirmHandoff", params);
        });

        bridge.registerHandler("downloader.dismissHandoff", [](const json& params) -> json {
            return DownloaderBridge::instance().invoke("dismissHandoff", params);
        });

        bridge.registerHandler("downloader.pause", [](const json& params) -> json {
            return DownloaderBridge::instance().invoke("pause", params);
        });

        bridge.registerHandler("downloader.resume", [](const json& params) -> json {
            return DownloaderBridge::instance().invoke("resume", params);
        });

        bridge.registerHandler("downloader.remove", [](const json& params) -> json {
            return DownloaderBridge::instance().invoke("remove", params);
        });

        bridge.registerHandler("downloader.setSpeedLimit", [](const json& params) -> json {
            return DownloaderBridge::instance().invoke("setSpeedLimit", params);
        });

        bridge.registerHandler("downloader.updateSettings", [](const json& params) -> json {
            return DownloaderBridge::instance().invoke("updateSettings", params);
        });

        bridge.registerHandler("downloader.browserStatus", [](const json&) -> json {
            return unwrapEngineResult(DownloaderBridge::instance().invoke("browserStatus"));
        });

        bridge.registerHandler("downloader.browserRegister", [](const json&) -> json {
            return DownloaderBridge::instance().invoke("browserRegister");
        });

        bridge.registerHandler("downloader.browserUnregister", [](const json&) -> json {
            return DownloaderBridge::instance().invoke("browserUnregister");
        });

        bridge.registerHandler("downloader.browserRepair", [](const json&) -> json {
            return DownloaderBridge::instance().invoke("browserRepair");
        });

        bridge.registerHandler("downloader.probe", [](const json& params) -> json {
            return DownloaderBridge::instance().invoke("probe", params);
        });

        bridge.registerHandler("downloader.clearCompleted", [](const json&) -> json {
            return DownloaderBridge::instance().invoke("clearCompleted");
        });

        bridge.registerHandler("downloader.refreshUrl", [](const json& params) -> json {
            return DownloaderBridge::instance().invoke("refreshUrl", params);
        });

        bridge.registerHandler("downloader.computeChecksum", [](const json& params) -> json {
            return DownloaderBridge::instance().invoke("computeChecksum", params);
        });

        bridge.registerHandler("downloader.resolveCategory", [](const json& params) -> json {
            return DownloaderBridge::instance().invoke("resolveCategory", params);
        });

        bridge.registerHandler("downloader.openFile", [](const json& params) -> json {
            const std::string pathUtf8 = params.value("path", "");
            if (pathUtf8.empty()) {
                return json{{"ok", false}, {"error", "empty path"}};
            }
            const std::wstring wpath = tools3000::core::WinUtils::utf8ToWstring(pathUtf8);
            std::error_code ec;
            if (!std::filesystem::exists(wpath, ec)) {
                return json{{"ok", false}, {"error", "file not found"}};
            }
            const bool ok = tools3000::core::WinUtils::openFile(wpath);
            return ok ? json{{"ok", true}} : json{{"ok", false}, {"error", "open failed"}};
        });

        bridge.registerHandler("downloader.showInFolder", [](const json& params) -> json {
            const std::string pathUtf8 = params.value("path", "");
            if (pathUtf8.empty()) {
                return json{{"ok", false}, {"error", "empty path"}};
            }
            const std::wstring wpath = tools3000::core::WinUtils::utf8ToWstring(pathUtf8);
            std::error_code ec;
            if (std::filesystem::exists(wpath, ec)) {
                const bool ok = tools3000::core::WinUtils::openFolderAndSelectItem(wpath);
                return ok ? json{{"ok", true}} : json{{"ok", false}, {"error", "open folder failed"}};
            }
            const std::filesystem::path parentDir = std::filesystem::path(wpath).parent_path();
            if (!parentDir.empty() && std::filesystem::is_directory(parentDir, ec)) {
                const bool ok = tools3000::core::WinUtils::openDirectory(parentDir.wstring());
                if (ok) {
                    return json{{"ok", true}, {"fallbackToParent", true}};
                }
                return json{{"ok", false}, {"error", "open folder failed"}};
            }
            return json{{"ok", false}, {"error", "file not found"}};
        });

        bridge.registerHandler("downloader.openExtensionStore", [](const json& params) -> json {
            const std::string url = params.value("url", "");
            if (!isSafeHttpUrl(url)) {
                return json{{"ok", false}, {"error", "invalid store url"}};
            }
            const std::wstring wurl = tools3000::core::WinUtils::utf8ToWstring(url);
            return json{{"ok", tools3000::core::WinUtils::openUrl(wurl)}};
        });

        bridge.registerHandler("downloader.openExtensionFolder", [](const json&) -> json {
            const json statusResp = DownloaderBridge::instance().invoke("browserStatus");
            const std::string folder = (statusResp.is_object() && statusResp.value("ok", false) && statusResp.contains("data"))
                ? statusResp["data"].value("extensionFolder", "")
                : "";
            if (folder.empty()) {
                return json{{"ok", false}, {"error", "extension folder not found"}};
            }
            const std::wstring wfolder = tools3000::core::WinUtils::utf8ToWstring(folder);
            std::error_code ec;
            if (!std::filesystem::is_directory(wfolder, ec)) {
                return json{{"ok", false}, {"error", "extension folder does not exist"}};
            }
            return json{{"ok", tools3000::core::WinUtils::openFolderAndSelectItem(wfolder)}};
        });
    }
};

} // namespace tools3000::downloader

extern "C" {

__declspec(dllexport) tools3000::core::IPlugin* CreatePlugin() {
    return new tools3000::downloader::DownloaderPlugin();
}

__declspec(dllexport) std::uint32_t GetPluginAbiVersion() {
    return 1;
}

}
