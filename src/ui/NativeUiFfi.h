#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// NativeUiFfi.h — Tools3000_NativeUi.dll C ABI 函数指针表（SearchWindow + TrayWindow）
// ─────────────────────────────────────────────────────────────────────────────

#ifndef TOOLS3000_UI_NATIVEUIFFI_H
#define TOOLS3000_UI_NATIVEUIFFI_H

#include <windows.h>
#include <cstdint>

namespace tools3000::ui {

using T3kNativeUiActionCallback = void (*)(void* userData, const char* actionJsonUtf8);

struct NativeUiDllApi {
    using InitFn = int32_t (*)(const char*, T3kNativeUiActionCallback, void*);
    using VoidFn = void (*)();
    using SetJsonFn = void (*)(const char*);
    using ShowFn = int32_t (*)(const char*);
    using SetFlagFn = void (*)(int32_t);
    using GetHwndFn = intptr_t (*)();
    using GetFlagFn = int32_t (*)();
    using GetRectFn = int32_t (*)(int32_t*, int32_t*, int32_t*, int32_t*);
    using RunLocksmithFn = int32_t (*)(const char*, const char*, const char*);

    HMODULE module = nullptr;
    InitFn init = nullptr;
    VoidFn shutdown = nullptr;
    SetJsonFn setAppearance = nullptr;

    // SearchWindow exports
    ShowFn searchShow = nullptr;
    VoidFn searchHide = nullptr;
    VoidFn searchMinimize = nullptr;
    SetFlagFn searchSetMaximized = nullptr;
    SetFlagFn searchSetPinned = nullptr;
    SetJsonFn searchSetResults = nullptr;
    SetJsonFn searchSetState = nullptr;
    VoidFn searchFocusInput = nullptr;
    SetJsonFn searchShowToast = nullptr;
    GetHwndFn searchGetHwnd = nullptr;
    GetFlagFn searchIsVisible = nullptr;
    GetFlagFn searchIsMinimized = nullptr;
    GetFlagFn searchIsForeground = nullptr;
    GetFlagFn searchIsMaximized = nullptr;
    GetFlagFn searchIsPinned = nullptr;
    GetRectFn searchGetRect = nullptr;

    // TrayWindow exports
    ShowFn trayShow = nullptr;
    VoidFn trayHide = nullptr;
    SetJsonFn traySetState = nullptr;
    GetHwndFn trayGetHwnd = nullptr;
    GetFlagFn trayIsVisible = nullptr;

    // QuickTranslate exports
    ShowFn translatePresent = nullptr;
    VoidFn translateHide = nullptr;
    GetHwndFn translateGetHwnd = nullptr;
    GetFlagFn translateIsVisible = nullptr;

    // FileLocksmith standalone blocking export
    RunLocksmithFn locksmithRunBlocking = nullptr;

    bool isLoaded() const noexcept {
        return module != nullptr && init != nullptr && shutdown != nullptr &&
               searchShow != nullptr && trayShow != nullptr;
    }

    bool load(const wchar_t* dllPath) noexcept {
        if (isLoaded()) return true;
        HMODULE h = LoadLibraryW(dllPath);
        if (!h) return false;
        auto resolve = [h](const char* name) noexcept -> FARPROC {
            return GetProcAddress(h, name);
        };

        init = reinterpret_cast<InitFn>(resolve("t3k_native_ui_init"));
        shutdown = reinterpret_cast<VoidFn>(resolve("t3k_native_ui_shutdown"));
        setAppearance = reinterpret_cast<SetJsonFn>(resolve("t3k_native_ui_set_appearance"));

        searchShow = reinterpret_cast<ShowFn>(resolve("t3k_search_ui_show"));
        searchHide = reinterpret_cast<VoidFn>(resolve("t3k_search_ui_hide"));
        searchMinimize = reinterpret_cast<VoidFn>(resolve("t3k_search_ui_minimize"));
        searchSetMaximized = reinterpret_cast<SetFlagFn>(resolve("t3k_search_ui_set_maximized"));
        searchSetPinned = reinterpret_cast<SetFlagFn>(resolve("t3k_search_ui_set_pinned"));
        searchSetResults = reinterpret_cast<SetJsonFn>(resolve("t3k_search_ui_set_results"));
        searchSetState = reinterpret_cast<SetJsonFn>(resolve("t3k_search_ui_set_state"));
        searchFocusInput = reinterpret_cast<VoidFn>(resolve("t3k_search_ui_focus_input"));
        searchShowToast = reinterpret_cast<SetJsonFn>(resolve("t3k_search_ui_show_toast"));
        searchGetHwnd = reinterpret_cast<GetHwndFn>(resolve("t3k_search_ui_get_hwnd"));
        searchIsVisible = reinterpret_cast<GetFlagFn>(resolve("t3k_search_ui_is_visible"));
        searchIsMinimized = reinterpret_cast<GetFlagFn>(resolve("t3k_search_ui_is_minimized"));
        searchIsForeground = reinterpret_cast<GetFlagFn>(resolve("t3k_search_ui_is_foreground"));
        searchIsMaximized = reinterpret_cast<GetFlagFn>(resolve("t3k_search_ui_is_maximized"));
        searchIsPinned = reinterpret_cast<GetFlagFn>(resolve("t3k_search_ui_is_pinned"));
        searchGetRect = reinterpret_cast<GetRectFn>(resolve("t3k_search_ui_get_rect"));

        trayShow = reinterpret_cast<ShowFn>(resolve("t3k_tray_ui_show"));
        trayHide = reinterpret_cast<VoidFn>(resolve("t3k_tray_ui_hide"));
        traySetState = reinterpret_cast<SetJsonFn>(resolve("t3k_tray_ui_set_state"));
        trayGetHwnd = reinterpret_cast<GetHwndFn>(resolve("t3k_tray_ui_get_hwnd"));
        trayIsVisible = reinterpret_cast<GetFlagFn>(resolve("t3k_tray_ui_is_visible"));

        translatePresent = reinterpret_cast<ShowFn>(resolve("t3k_translate_ui_present"));
        translateHide = reinterpret_cast<VoidFn>(resolve("t3k_translate_ui_hide"));
        translateGetHwnd = reinterpret_cast<GetHwndFn>(resolve("t3k_translate_ui_get_hwnd"));
        translateIsVisible = reinterpret_cast<GetFlagFn>(resolve("t3k_translate_ui_is_visible"));
        locksmithRunBlocking = reinterpret_cast<RunLocksmithFn>(resolve("t3k_locksmith_ui_run_blocking"));

        if (!init || !shutdown || !setAppearance ||
            !searchShow || !searchHide || !searchMinimize || !searchSetMaximized ||
            !searchSetPinned || !searchSetResults || !searchSetState || !searchFocusInput ||
            !searchShowToast || !searchGetHwnd || !searchIsVisible || !searchIsMinimized ||
            !searchIsForeground || !searchIsMaximized || !searchIsPinned || !searchGetRect ||
            !trayShow || !trayHide || !traySetState || !trayGetHwnd || !trayIsVisible) {
            FreeLibrary(h);
            *this = NativeUiDllApi{};
            return false;
        }
        module = h;
        return true;
    }

    void unload() noexcept {
        if (module) {
            FreeLibrary(module);
        }
        *this = NativeUiDllApi{};
    }
};

}  // namespace tools3000::ui

#endif  // TOOLS3000_UI_NATIVEUIFFI_H
