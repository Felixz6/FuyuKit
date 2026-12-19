#pragma once
#include <windows.h>

extern "C"
#ifdef EXPLORERTAP_EXPORTS
__declspec(dllexport)
#else
__declspec(dllimport)
#endif
HRESULT EnsureTaskbarTapInjected(HWND taskbarWindow, DWORD* outExplorerPid);

using PFN_ENSURE_TASKBAR_TAP_INJECTED = decltype(&EnsureTaskbarTapInjected);
