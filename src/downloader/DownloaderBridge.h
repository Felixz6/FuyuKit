#pragma once

#ifndef TOOLS3000_DOWNLOADER_BRIDGE_H
#define TOOLS3000_DOWNLOADER_BRIDGE_H

#include <windows.h>

#include <functional>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>

namespace tools3000::downloader {

class DownloaderBridge {
public:
    using EventHandler = std::function<void(const std::string& eventName, const std::string& payloadJson)>;

    static DownloaderBridge& instance();

    bool initialize(EventHandler onEvent);
    void shutdown();

    bool isReady() const;
    nlohmann::json invoke(const std::string& method, const nlohmann::json& params = nlohmann::json::object());

private:
    DownloaderBridge() = default;
    ~DownloaderBridge();
    DownloaderBridge(const DownloaderBridge&) = delete;
    DownloaderBridge& operator=(const DownloaderBridge&) = delete;

    using EventCallbackFn = void (*)(const char* eventName, const char* payloadJson, void* userData);
    using InitFn = int (*)(const char* hostExeUtf8, EventCallbackFn cb, void* userData);
    using ShutdownFn = void (*)();
    using InvokeFn = char* (*)(const char* methodUtf8, const char* paramsJsonUtf8);
    using FreeStringFn = void (*)(char* ptr);

    static void onRustEvent(const char* eventName, const char* payloadJson, void* userData);

    mutable std::mutex m_mutex;
    HMODULE m_module = nullptr;
    InitFn m_init = nullptr;
    ShutdownFn m_shutdown = nullptr;
    InvokeFn m_invoke = nullptr;
    FreeStringFn m_freeString = nullptr;
    EventHandler m_eventHandler;
    bool m_initialized = false;
};

} // namespace tools3000::downloader

#endif // TOOLS3000_DOWNLOADER_BRIDGE_H
