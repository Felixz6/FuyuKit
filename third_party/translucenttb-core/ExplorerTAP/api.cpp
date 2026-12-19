// Adapted from TranslucentTB (GPL-3.0, commit 62276f0d1b43be03ada0ae90063f2cb95a74c2f3)
#include "api.hpp"
#include <windows.h>

#include "tap_compat.hpp"
#include "tap_constants.hpp"
#include "tapsite.hpp"

namespace {

LRESULT CALLBACK CallWndProc(int nCode, WPARAM wParam, LPARAM lParam) noexcept
{
	return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

bool IsTapAlreadyActive(DWORD pid) noexcept
{
	wchar_t name[96]{};
	FormatTapEventName(name, TAP_ACTIVE_EVENT_FMT, pid);
	tap_compat::UniqueHandle active(OpenEventW(SYNCHRONIZE, FALSE, name));
	return static_cast<bool>(active);
}

} // namespace

HRESULT EnsureTaskbarTapInjected(HWND taskbarWindow, DWORD* outExplorerPid) try
{
	if (!taskbarWindow) [[unlikely]]
	{
		return E_INVALIDARG;
	}

	DWORD pid = 0;
	const DWORD tid = GetWindowThreadProcessId(taskbarWindow, &pid);
	if (!tid || !pid) [[unlikely]]
	{
		return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
	}
	if (outExplorerPid)
	{
		*outExplorerPid = pid;
	}

	if (!IsTapAlreadyActive(pid))
	{
		wchar_t statusName[96]{};
		FormatTapEventName(statusName, TAP_STATUS_MAP_FMT, pid);
		tap_compat::UniqueHandle statusMapping = tap_compat::CreateMediumMapping(statusName, sizeof(TapInitStatus));
		if (statusMapping)
		{
			if (auto* st = static_cast<TapInitStatus*>(MapViewOfFile(statusMapping.get(), FILE_MAP_WRITE, 0, 0, sizeof(TapInitStatus))))
			{
				*st = TapInitStatus{};
				UnmapViewOfFile(st);
			}
		}

		wchar_t injectName[96]{};
		FormatTapEventName(injectName, TAP_INJECT_EVENT_FMT, pid);
		HRESULT eventHr = S_OK;
		const auto injectEvent = tap_compat::CreateMediumEvent(injectName, true, true, &eventHr);
		if (!injectEvent) [[unlikely]]
		{
			return eventHr;
		}

		const auto readyEvent = TAPSite::GetReadyEvent(pid, &eventHr);
		if (!readyEvent) [[unlikely]]
		{
			return eventHr;
		}
		ResetEvent(readyEvent.get());

		tap_compat::UniqueHhook hook(SetWindowsHookExW(
			WH_CALLWNDPROC, CallWndProc, tap_compat::GetModuleInstanceHandle(), tid));
		if (!hook) [[unlikely]]
		{
			return HRESULT_FROM_WIN32(GetLastError());
		}

		SendNotifyMessageW(taskbarWindow, WM_NULL, 0, 0);

		static constexpr DWORD kReadyTimeoutMs =
#ifdef _DEBUG
			INFINITE;
#else
			25000;
#endif
		if (!readyEvent.wait(kReadyTimeoutMs)) [[unlikely]]
		{
			return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
		}

		if (statusMapping)
		{
			if (auto* st = static_cast<const TapInitStatus*>(MapViewOfFile(statusMapping.get(), FILE_MAP_READ, 0, 0, sizeof(TapInitStatus))))
			{
				const HRESULT ixdeHr = st->ixdeHr;
				const HRESULT setSiteHr = st->setSiteHr;
				UnmapViewOfFile(st);
				if (FAILED(ixdeHr)) return ixdeHr;
				if (FAILED(setSiteHr)) return setSiteHr;
			}
		}
	}

	return S_OK;
}
catch (...)
{
	return winrt::to_hresult();
}
