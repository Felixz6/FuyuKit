#pragma once
#include <cstdint>
#include <cstdio>
#include <windows.h>

inline constexpr std::uint32_t TAP_API_VERSION = 2;
inline constexpr std::uint32_t TAP_PIPE_MAGIC = 0x544B5946u; // 'FYKT'

// Dedicated COM CLSID for in-process XAML diagnostics TAPSite activation inside explorer.exe.
// {e6bf1e34-941b-4b3f-affb-6fcd35967360}
inline constexpr GUID CLSID_TAPSite = {
	0xe6bf1e34, 0x941b, 0x4b3f, { 0xaf, 0xfb, 0x6f, 0xcd, 0x35, 0x96, 0x73, 0x60 }
};

enum class TapBrush : std::uint32_t {
	Acrylic = 0,
	SolidColor = 1,
};

enum class TapCommand : std::uint32_t {
	GetVersion = 1,
	SetAppearance = 2,
	SetBlur = 3,
	RestoreTaskbar = 4,
	SetBorderVisibility = 5,
	RestoreAll = 6,
	WatchHostProcess = 7,
};

#pragma pack(push, 1)
struct TapPipeRequest {
	std::uint32_t magic = TAP_PIPE_MAGIC;
	std::uint32_t version = TAP_API_VERSION;
	std::uint32_t command = 0;
	std::uint32_t arg0 = 0;        // brush / visible / hostPid
	std::uint64_t taskbarHwnd = 0; // HWND serialized as uint64
	std::uint32_t colorAbgr = 0;
	float blurAmount = 0.0f;
};

struct TapPipeResponse {
	std::int32_t hr = 0;
	std::uint32_t value = 0;
};
#pragma pack(pop)

inline constexpr wchar_t TAP_INJECT_EVENT_FMT[] = L"Local\\FuyuKit.TaskbarTap.Inject.%lu";
inline constexpr wchar_t TAP_ACTIVE_EVENT_FMT[] = L"Local\\FuyuKit.TaskbarTap.Active.%lu";
inline constexpr wchar_t TAP_READY_EVENT_FMT[] = L"Local\\FuyuKit.TaskbarTap.Ready.%lu";
inline constexpr wchar_t TAP_STATUS_MAP_FMT[] = L"Local\\FuyuKit.TaskbarTap.Status.%lu";
inline constexpr wchar_t TAP_PIPE_NAME_FMT[] = L"\\\\.\\pipe\\FuyuKit.TaskbarTap.%lu";

struct TapInitStatus {
	DWORD stage;      // 1=DllMainThread, 2=DllLocated, 3=WuxLoaded, 4=IxdeFound, 5=IxdeLoop, 6=IxdeOk, 7=SetSite, 8=VtwReady
	LONG ixdeHr;
	DWORD attempts;
	LONG setSiteHr;
};

inline void FormatTapEventName(wchar_t (&buf)[96], const wchar_t* fmt, DWORD pid) noexcept
{
	_snwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, pid);
}
