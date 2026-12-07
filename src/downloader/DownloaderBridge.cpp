#include "downloader/DownloaderBridge.h"

#include "core/logger/Logger.h"
#include "core/utils/WinUtils.h"

#include <filesystem>
#include <vector>

namespace tools3000::downloader {

namespace {

std::wstring getCurrentHostExePath() {
    wchar_t buf[MAX_PATH * 2] = {};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0 || len >= std::size(buf)) {
        return {};
    }
    return std::wstring(buf, len);
}

std::filesystem::path locateRustEngineDll() {
    const std::filesystem::path hostExe(getCurrentHostExePath());
    const std::filesystem::path hostDir = hostExe.parent_path();

    std::vector<std::filesystem::path> candidates;
    if (!hostDir.empty()) {
        candidates.push_back(hostDir / L"tools3000_downloader_rs.dll");
        candidates.push_back(hostDir / L"plugins" / L"tools3000_downloader_rs.dll");
    }

    HMODULE selfMod = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&locateRustEngineDll),
            &selfMod) &&
        selfMod) {
        wchar_t modBuf[MAX_PATH * 2] = {};
        const DWORD len = GetModuleFileNameW(selfMod, modBuf, static_cast<DWORD>(std::size(modBuf)));
        if (len > 0 && len < std::size(modBuf)) {
            const std::filesystem::path modDir = std::filesystem::path(modBuf, modBuf + len).parent_path();
            candidates.push_back(modDir / L"tools3000_downloader_rs.dll");
            if (modDir.has_parent_path()) {
                candidates.push_back(modDir.parent_path() / L"tools3000_downloader_rs.dll");
            }
        }
    }

    for (const auto& candidate : candidates) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(candidate, ec)) {
            return candidate;
        }
    }
    return {};
}

} // namespace

DownloaderBridge& DownloaderBridge::instance() {
    static DownloaderBridge inst;
    return inst;
}

DownloaderBridge::~DownloaderBridge() {
    shutdown();
}

void DownloaderBridge::onRustEvent(const char* eventName, const char* payloadJson, void* userData) {
    if (!eventName || !payloadJson || !userData) {
        return;
    }
    auto* self = static_cast<DownloaderBridge*>(userData);
    EventHandler handler;
    {
        std::lock_guard<std::mutex> lock(self->m_mutex);
        handler = self->m_eventHandler;
    }
    if (handler) {
        handler(std::string(eventName), std::string(payloadJson));
    }
}

bool DownloaderBridge::initialize(EventHandler onEvent) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_initialized) {
        m_eventHandler = std::move(onEvent);
        return true;
    }

    const auto dllPath = locateRustEngineDll();
    if (dllPath.empty()) {
        LOG_ERROR("DownloaderBridge: tools3000_downloader_rs.dll not found");
        return false;
    }

    HMODULE mod = LoadLibraryW(dllPath.c_str());
    if (!mod) {
        LOG_ERROR("DownloaderBridge: failed to load tools3000_downloader_rs.dll, error={}",
                  GetLastError());
        return false;
    }

    auto initFn = reinterpret_cast<InitFn>(GetProcAddress(mod, "fuyu_downloader_init"));
    auto shutdownFn = reinterpret_cast<ShutdownFn>(GetProcAddress(mod, "fuyu_downloader_shutdown"));
    auto invokeFn = reinterpret_cast<InvokeFn>(GetProcAddress(mod, "fuyu_downloader_invoke"));
    auto freeFn = reinterpret_cast<FreeStringFn>(GetProcAddress(mod, "fuyu_downloader_free_string"));

    if (!initFn || !shutdownFn || !invokeFn || !freeFn) {
        LOG_ERROR("DownloaderBridge: missing required exports in tools3000_downloader_rs.dll");
        FreeLibrary(mod);
        return false;
    }

    m_module = mod;
    m_init = initFn;
    m_shutdown = shutdownFn;
    m_invoke = invokeFn;
    m_freeString = freeFn;
    m_eventHandler = std::move(onEvent);

    const std::string hostExeUtf8 = tools3000::core::WinUtils::wstringToUtf8(getCurrentHostExePath());
    const int rc = m_init(hostExeUtf8.c_str(), &DownloaderBridge::onRustEvent, this);
    if (rc != 0) {
        LOG_ERROR("DownloaderBridge: fuyu_downloader_init failed with code {}", rc);
        m_eventHandler = nullptr;
        FreeLibrary(m_module);
        m_module = nullptr;
        m_init = nullptr;
        m_shutdown = nullptr;
        m_invoke = nullptr;
        m_freeString = nullptr;
        return false;
    }

    m_initialized = true;
    LOG_INFO("DownloaderBridge: initialized Rust mdm-engine + browser IPC listener");
    return true;
}

void DownloaderBridge::shutdown() {
    ShutdownFn shutdownFn = nullptr;
    HMODULE mod = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_initialized && !m_module) {
            return;
        }
        m_initialized = false;
        m_eventHandler = nullptr;
        shutdownFn = m_shutdown;
        mod = m_module;
        m_init = nullptr;
        m_shutdown = nullptr;
        m_invoke = nullptr;
        m_freeString = nullptr;
        m_module = nullptr;
    }

    if (shutdownFn) {
        shutdownFn();
    }
    if (mod) {
        FreeLibrary(mod);
    }
}

bool DownloaderBridge::isReady() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_initialized && m_invoke != nullptr;
}

nlohmann::json DownloaderBridge::invoke(const std::string& method, const nlohmann::json& params) {
    InvokeFn invokeFn = nullptr;
    FreeStringFn freeFn = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_initialized || !m_invoke || !m_freeString) {
            return nlohmann::json{{"ok", false}, {"error", "downloader engine is not initialized"}};
        }
        invokeFn = m_invoke;
        freeFn = m_freeString;
    }

    const std::string paramsStr = params.dump();
    char* raw = invokeFn(method.c_str(), paramsStr.c_str());
    if (!raw) {
        return nlohmann::json{{"ok", false}, {"error", "empty response from downloader engine"}};
    }

    std::string responseStr(raw);
    freeFn(raw);

    try {
        return nlohmann::json::parse(responseStr);
    } catch (const std::exception& e) {
        return nlohmann::json{{"ok", false}, {"error", std::string("invalid JSON from engine: ") + e.what()}};
    }
}

} // namespace tools3000::downloader
