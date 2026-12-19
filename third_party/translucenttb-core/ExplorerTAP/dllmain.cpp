// Adapted from TranslucentTB (GPL-3.0, commit 62276f0d1b43be03ada0ae90063f2cb95a74c2f3)
#include <windows.h>

#include "tap_compat.hpp"
#include "tap_constants.hpp"
#include "tapsite.hpp"

BOOL WINAPI DllMain(HINSTANCE hInstance, DWORD fdwReason, LPVOID) noexcept
{
	if (fdwReason == DLL_PROCESS_ATTACH)
	{
		tap_compat::g_moduleInstance = hInstance;
		DisableThreadLibraryCalls(hInstance);

		const DWORD pid = GetCurrentProcessId();
		wchar_t injectName[96]{};
		FormatTapEventName(injectName, TAP_INJECT_EVENT_FMT, pid);

		// Only start TAP installation when the host explicitly armed the inject sentinel for this PID.
		HANDLE injectEvent = OpenEventW(SYNCHRONIZE, FALSE, injectName);
		if (injectEvent)
		{
			CloseHandle(injectEvent);

			wchar_t activeName[96]{};
			FormatTapEventName(activeName, TAP_ACTIVE_EVENT_FMT, pid);
			HANDLE activeEvent = OpenEventW(SYNCHRONIZE, FALSE, activeName);
			if (activeEvent)
			{
				CloseHandle(activeEvent);
				return TRUE;
			}

			tap_compat::UniqueHandle thread(CreateThread(nullptr, 0, TAPSite::Install, nullptr, 0, nullptr));
			if (!thread)
			{
				return FALSE;
			}
		}
	}

	return TRUE;
}
