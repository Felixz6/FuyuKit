#pragma once
#include <Unknwn.h>
#include <windows.h>
#include <oleauto.h>
#include <sddl.h>
#include <winrt/base.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.h>
#include <bit>
#include <coroutine>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>

namespace winrt::Windows {
	namespace Foundation::Numerics {}
	namespace Graphics::Effects {}
	namespace UI {
		namespace Composition {}
		namespace Xaml::Hosting {}
	}
}

namespace wf = winrt::Windows::Foundation;
namespace wfn = winrt::Windows::Foundation::Numerics;
namespace wge = winrt::Windows::Graphics::Effects;
namespace wuc = winrt::Windows::UI::Composition;
namespace wux = winrt::Windows::UI::Xaml;
namespace wuxh = winrt::Windows::UI::Xaml::Hosting;

namespace tap_compat {

// Keep module instance handle supplied via DllMain so callers never depend on WIL globals.
inline HINSTANCE g_moduleInstance = nullptr;

inline HINSTANCE GetModuleInstanceHandle() noexcept
{
	return g_moduleInstance;
}

class UniqueHandle {
public:
	UniqueHandle() noexcept = default;
	explicit UniqueHandle(HANDLE h) noexcept : m_handle(h) {}
	~UniqueHandle() noexcept { reset(); }

	UniqueHandle(const UniqueHandle&) = delete;
	UniqueHandle& operator=(const UniqueHandle&) = delete;

	UniqueHandle(UniqueHandle&& other) noexcept : m_handle(std::exchange(other.m_handle, nullptr)) {}
	UniqueHandle& operator=(UniqueHandle&& other) noexcept
	{
		if (this != &other)
		{
			reset(std::exchange(other.m_handle, nullptr));
		}
		return *this;
	}

	explicit operator bool() const noexcept { return m_handle != nullptr && m_handle != INVALID_HANDLE_VALUE; }
	HANDLE get() const noexcept { return m_handle; }
	HANDLE* put() noexcept { reset(); return &m_handle; }
	HANDLE release() noexcept { return std::exchange(m_handle, nullptr); }

	void reset(HANDLE h = nullptr) noexcept
	{
		if (m_handle != nullptr && m_handle != INVALID_HANDLE_VALUE)
		{
			CloseHandle(m_handle);
		}
		m_handle = h;
	}

	void SetEvent() const noexcept
	{
		if (m_handle)
		{
			::SetEvent(m_handle);
		}
	}

	bool wait(DWORD timeoutMs) const noexcept
	{
		return m_handle && WaitForSingleObject(m_handle, timeoutMs) == WAIT_OBJECT_0;
	}

private:
	HANDLE m_handle = nullptr;
};

class UniqueHhook {
public:
	UniqueHhook() noexcept = default;
	explicit UniqueHhook(HHOOK h) noexcept : m_hook(h) {}
	~UniqueHhook() noexcept { reset(); }

	UniqueHhook(const UniqueHhook&) = delete;
	UniqueHhook& operator=(const UniqueHhook&) = delete;
	UniqueHhook(UniqueHhook&& other) noexcept : m_hook(std::exchange(other.m_hook, nullptr)) {}
	UniqueHhook& operator=(UniqueHhook&& other) noexcept
	{
		if (this != &other) reset(std::exchange(other.m_hook, nullptr));
		return *this;
	}

	explicit operator bool() const noexcept { return m_hook != nullptr; }
	HHOOK get() const noexcept { return m_hook; }
	void reset(HHOOK h = nullptr) noexcept
	{
		if (m_hook) UnhookWindowsHookEx(m_hook);
		m_hook = h;
	}

private:
	HHOOK m_hook = nullptr;
};

class UniqueHmodule {
public:
	UniqueHmodule() noexcept = default;
	explicit UniqueHmodule(HMODULE h) noexcept : m_mod(h) {}
	~UniqueHmodule() noexcept { reset(); }

	UniqueHmodule(const UniqueHmodule&) = delete;
	UniqueHmodule& operator=(const UniqueHmodule&) = delete;
	UniqueHmodule(UniqueHmodule&& other) noexcept : m_mod(std::exchange(other.m_mod, nullptr)) {}
	UniqueHmodule& operator=(UniqueHmodule&& other) noexcept
	{
		if (this != &other) reset(std::exchange(other.m_mod, nullptr));
		return *this;
	}

	explicit operator bool() const noexcept { return m_mod != nullptr; }
	HMODULE get() const noexcept { return m_mod; }
	void reset(HMODULE h = nullptr) noexcept
	{
		if (m_mod) FreeLibrary(m_mod);
		m_mod = h;
	}

private:
	HMODULE m_mod = nullptr;
};

class UniqueBstr {
public:
	UniqueBstr() noexcept = default;
	explicit UniqueBstr(BSTR b) noexcept : m_bstr(b) {}
	~UniqueBstr() noexcept
	{
		if (m_bstr) SysFreeString(m_bstr);
	}

	UniqueBstr(const UniqueBstr&) = delete;
	UniqueBstr& operator=(const UniqueBstr&) = delete;

	BSTR get() const noexcept { return m_bstr; }

private:
	BSTR m_bstr = nullptr;
};

class UniqueWait {
public:
	UniqueWait() noexcept = default;
	~UniqueWait() noexcept
	{
		if (m_wait) UnregisterWaitEx(m_wait, nullptr);
	}

	UniqueWait(const UniqueWait&) = delete;
	UniqueWait& operator=(const UniqueWait&) = delete;

	HANDLE get() const noexcept { return m_wait; }
	HANDLE* put() noexcept { return &m_wait; }
	HANDLE release() noexcept { return std::exchange(m_wait, nullptr); }

private:
	HANDLE m_wait = nullptr;
};

class UniqueWindowDc {
public:
	UniqueWindowDc(HDC hdc, HWND hwnd) noexcept : m_hdc(hdc), m_hwnd(hwnd) {}
	~UniqueWindowDc() noexcept
	{
		if (m_hdc) ReleaseDC(m_hwnd, m_hdc);
	}

	UniqueWindowDc(const UniqueWindowDc&) = delete;
	UniqueWindowDc& operator=(const UniqueWindowDc&) = delete;

	explicit operator bool() const noexcept { return m_hdc != nullptr; }
	HDC get() const noexcept { return m_hdc; }

private:
	HDC m_hdc = nullptr;
	HWND m_hwnd = nullptr;
};

inline std::pair<std::filesystem::path, HRESULT> GetDllLocation(HMODULE hModule)
{
	std::wstring buf(MAX_PATH, L'\0');
	for (;;)
	{
		const DWORD copied = GetModuleFileNameW(hModule, buf.data(), static_cast<DWORD>(buf.size()));
		if (copied == 0)
		{
			return { {}, HRESULT_FROM_WIN32(GetLastError()) };
		}
		if (copied < buf.size())
		{
			buf.resize(copied);
			return { std::filesystem::path(std::move(buf)), S_OK };
		}
		if (buf.size() >= 32768)
		{
			return { {}, HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) };
		}
		buf.resize(buf.size() * 2);
	}
}

inline winrt::Windows::UI::Color ColorFromABGR(std::uint32_t abgr) noexcept
{
	// ABGR in memory (little-endian): R, G, B, A bytes.
	const std::uint8_t r = static_cast<std::uint8_t>(abgr & 0xFFu);
	const std::uint8_t g = static_cast<std::uint8_t>((abgr >> 8) & 0xFFu);
	const std::uint8_t b = static_cast<std::uint8_t>((abgr >> 16) & 0xFFu);
	const std::uint8_t a = static_cast<std::uint8_t>((abgr >> 24) & 0xFFu);
	return winrt::Windows::UI::Color{ a, r, g, b };
}

// Create a manual-reset named event whose DACL and mandatory label allow a Medium-IL
// explorer.exe in the same session to open and signal it even if the host runs elevated.
inline PSECURITY_DESCRIPTOR BuildCurrentUserMediumSd() noexcept
{
	// Grant SYSTEM, Administrators, and the exact current user SID access with Medium mandatory label,
	// so both Medium-IL and elevated High-IL FuyuKit processes of the same user can communicate cleanly.
	std::wstring sddl = L"D:(A;;GA;;;SY)(A;;GA;;;BA)";
	HANDLE token = nullptr;
	if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
	{
		DWORD needed = 0;
		GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
		if (needed > 0 && needed <= 512)
		{
			BYTE buf[512]{};
			if (GetTokenInformation(token, TokenUser, buf, needed, &needed))
			{
				const auto* user = reinterpret_cast<const TOKEN_USER*>(buf);
				LPWSTR sidStr = nullptr;
				if (ConvertSidToStringSidW(user->User.Sid, &sidStr) && sidStr)
				{
					sddl += L"(A;;GA;;;";
					sddl += sidStr;
					sddl += L")";
					LocalFree(sidStr);
				}
			}
		}
		CloseHandle(token);
	}
	else
	{
		sddl += L"(A;;GA;;;AU)";
	}
	sddl += L"S:(ML;;NW;;;ME)";

	PSECURITY_DESCRIPTOR sd = nullptr;
	ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr);
	return sd;
}

inline UniqueHandle CreateMediumEvent(const wchar_t* name, bool manualReset, bool initialState, HRESULT* outHr = nullptr) noexcept
{
	PSECURITY_DESCRIPTOR sd = BuildCurrentUserMediumSd();
	SECURITY_ATTRIBUTES sa{};
	LPSECURITY_ATTRIBUTES psa = nullptr;
	if (sd)
	{
		sa.nLength = sizeof(sa);
		sa.lpSecurityDescriptor = sd;
		sa.bInheritHandle = FALSE;
		psa = &sa;
	}

	HANDLE h = CreateEventW(psa, manualReset ? TRUE : FALSE, initialState ? TRUE : FALSE, name);
	const DWORD err = h ? ERROR_SUCCESS : GetLastError();
	if (sd)
	{
		LocalFree(sd);
	}
	if (outHr)
	{
		*outHr = h ? S_OK : HRESULT_FROM_WIN32(err);
	}
	return UniqueHandle(h);
}

inline UniqueHandle CreateMediumMapping(const wchar_t* name, DWORD sizeBytes) noexcept
{
	PSECURITY_DESCRIPTOR sd = BuildCurrentUserMediumSd();
	SECURITY_ATTRIBUTES sa{};
	LPSECURITY_ATTRIBUTES psa = nullptr;
	if (sd)
	{
		sa.nLength = sizeof(sa);
		sa.lpSecurityDescriptor = sd;
		sa.bInheritHandle = FALSE;
		psa = &sa;
	}

	HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, psa, PAGE_READWRITE, 0, sizeBytes, name);
	if (sd)
	{
		LocalFree(sd);
	}
	return UniqueHandle(h);
}

struct ResumeForegroundAwaiter {
	winrt::Windows::System::DispatcherQueue queue;
	bool queued = false;

	bool await_ready() const noexcept
	{
		return queue == nullptr || queue.HasThreadAccess();
	}

	bool await_suspend(std::coroutine_handle<> handle)
	{
		queued = queue.TryEnqueue([handle]() { handle(); });
		return queued;
	}

	void await_resume() const noexcept {}
};

inline ResumeForegroundAwaiter ResumeForeground(winrt::Windows::System::DispatcherQueue queue) noexcept
{
	return ResumeForegroundAwaiter{ std::move(queue) };
}

template<class T>
struct SimpleFactory : winrt::implements<SimpleFactory<T>, IClassFactory, winrt::non_agile>
{
	HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppvObject) override try
	{
		if (!pUnkOuter)
		{
			*ppvObject = nullptr;
			return winrt::make<T>().as(riid, ppvObject);
		}
		return CLASS_E_NOAGGREGATION;
	}
	catch (...)
	{
		return winrt::to_hresult();
	}

	HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) noexcept override
	{
		if (fLock)
		{
			++winrt::get_module_lock();
		}
		else
		{
			--winrt::get_module_lock();
		}
		return S_OK;
	}
};

} // namespace tap_compat
