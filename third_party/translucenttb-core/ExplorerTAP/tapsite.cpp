// Adapted from TranslucentTB (GPL-3.0, commit 62276f0d1b43be03ada0ae90063f2cb95a74c2f3)
#include "tapsite.hpp"
#include <format>
#include <thread>

#include "tap_constants.hpp"

using PFN_INITIALIZE_XAML_DIAGNOSTICS_EX = decltype(&InitializeXamlDiagnosticsEx);

namespace {
HANDLE g_activeEvent = nullptr;

void UpdateTapStatus(DWORD pid, DWORD stage, HRESULT ixdeHr, DWORD attempts, HRESULT setSiteHr) noexcept
{
	wchar_t mapName[96]{};
	FormatTapEventName(mapName, TAP_STATUS_MAP_FMT, pid);
	tap_compat::UniqueHandle mapping = tap_compat::CreateMediumMapping(mapName, sizeof(TapInitStatus));
	if (!mapping) return;
	auto* status = static_cast<TapInitStatus*>(MapViewOfFile(mapping.get(), FILE_MAP_WRITE, 0, 0, sizeof(TapInitStatus)));
	if (!status) return;
	status->stage = stage;
	status->ixdeHr = ixdeHr;
	status->attempts = attempts;
	status->setSiteHr = setSiteHr;
	UnmapViewOfFile(status);
}
} // namespace

winrt::weak_ref<VisualTreeWatcher> TAPSite::s_VisualTreeWatcher;

tap_compat::UniqueHandle TAPSite::GetReadyEvent(DWORD pid, HRESULT* outHr) noexcept
{
	wchar_t readyName[96]{};
	FormatTapEventName(readyName, TAP_READY_EVENT_FMT, pid);
	return tap_compat::CreateMediumEvent(readyName, true, false, outHr);
}

DWORD TAPSite::Install(void*)
{
	const DWORD pid = GetCurrentProcessId();
	const auto event = GetReadyEvent(pid);
	UpdateTapStatus(pid, 1, S_OK, 0, S_OK);

	wchar_t activeName[96]{};
	FormatTapEventName(activeName, TAP_ACTIVE_EVENT_FMT, pid);
	tap_compat::UniqueHandle activeEvent = tap_compat::CreateMediumEvent(activeName, true, true);

	auto [location, hr] = tap_compat::GetDllLocation(tap_compat::GetModuleInstanceHandle());
	if (FAILED(hr)) [[unlikely]]
	{
		UpdateTapStatus(pid, 2, hr, 0, S_OK);
		event.SetEvent();
		return hr;
	}
	UpdateTapStatus(pid, 2, S_OK, 0, S_OK);

	const tap_compat::UniqueHmodule wux(LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
	if (!wux) [[unlikely]]
	{
		const HRESULT loadHr = HRESULT_FROM_WIN32(GetLastError());
		UpdateTapStatus(pid, 3, loadHr, 0, S_OK);
		event.SetEvent();
		return loadHr;
	}
	UpdateTapStatus(pid, 3, S_OK, 0, S_OK);

	const auto ixde = reinterpret_cast<PFN_INITIALIZE_XAML_DIAGNOSTICS_EX>(
		GetProcAddress(wux.get(), "InitializeXamlDiagnosticsEx"));
	if (!ixde) [[unlikely]]
	{
		const HRESULT procHr = HRESULT_FROM_WIN32(GetLastError());
		UpdateTapStatus(pid, 4, procHr, 0, S_OK);
		event.SetEvent();
		return procHr;
	}
	UpdateTapStatus(pid, 4, S_OK, 0, S_OK);

	const std::wstring locationStr = location.wstring();
	uint8_t attempts = 1;
	do
	{
		// XAML Diagnostics expects VisualDiagConnection<N> and only initializes once per thread.
		std::thread([&hr, ixde, pid, &locationStr, conn = std::format(L"VisualDiagConnection{}", static_cast<int>(attempts))]
		{
			hr = ixde(conn.c_str(), pid, nullptr, locationStr.c_str(), CLSID_TAPSite, nullptr);
		}).join();

		UpdateTapStatus(pid, SUCCEEDED(hr) ? 6 : 5, hr, attempts, S_OK);

		if (SUCCEEDED(hr))
		{
			// Keep the active sentinel alive for the lifetime of this explorer.exe process.
			if (!g_activeEvent && activeEvent)
			{
				g_activeEvent = activeEvent.release();
			}
			return S_OK;
		}

		if (hr == E_ACCESSDENIED)
		{
			break;
		}

		++attempts;
		Sleep(500);
	} while (FAILED(hr) && attempts <= 20);

	event.SetEvent();
	return hr;
}

HRESULT TAPSite::SetSite(IUnknown* pUnkSite) try
{
	const DWORD pid = GetCurrentProcessId();
	if (s_VisualTreeWatcher.get())
	{
		throw winrt::hresult_illegal_method_call();
	}

	site.copy_from(pUnkSite);

	if (site)
	{
		UpdateTapStatus(pid, 7, S_OK, 0, S_OK);
		s_VisualTreeWatcher = winrt::make_self<VisualTreeWatcher>(site, GetReadyEvent());
		UpdateTapStatus(pid, 8, S_OK, 0, S_OK);
	}

	return S_OK;
}
catch (...)
{
	const HRESULT hr = winrt::to_hresult();
	UpdateTapStatus(GetCurrentProcessId(), 7, S_OK, 0, hr);
	return hr;
}

HRESULT TAPSite::GetSite(REFIID riid, void** ppvSite) noexcept
{
	return site.as(riid, ppvSite);
}
