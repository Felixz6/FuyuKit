// Adapted from TranslucentTB (GPL-3.0, commit 62276f0d1b43be03ada0ae90063f2cb95a74c2f3)
#include "taskbarappearanceservice.hpp"
#include <CommCtrl.h>

#include "XamlBlurBrush.h"

TaskbarAppearanceService::TaskbarAppearanceService() :
	m_XamlThreadQueue(winrt::Windows::System::DispatcherQueue::GetForCurrentThread())
{
	wchar_t pipeBuf[96]{};
	FormatTapEventName(pipeBuf, TAP_PIPE_NAME_FMT, GetCurrentProcessId());
	m_PipeName = pipeBuf;
	StartPipeServer();
}

void TaskbarAppearanceService::StartPipeServer()
{
	HANDLE readyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	m_PipeStop.store(false);
	m_PipeThread = std::thread([this, readyEvent]() {
		PipeServerLoop(readyEvent);
	});
	if (readyEvent)
	{
		WaitForSingleObject(readyEvent, 2000);
		CloseHandle(readyEvent);
	}
}

void TaskbarAppearanceService::StopPipeServer() noexcept
{
	if (m_PipeStop.exchange(true))
	{
		return;
	}
	// Wake a blocking ConnectNamedPipe with a transient self-connect.
	if (!m_PipeName.empty())
	{
		HANDLE wake = CreateFileW(m_PipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
		if (wake != INVALID_HANDLE_VALUE)
		{
			CloseHandle(wake);
		}
	}
	if (m_PipeThread.joinable())
	{
		m_PipeThread.join();
	}
}

void TaskbarAppearanceService::PipeServerLoop(HANDLE readyEvent)
{
	PSECURITY_DESCRIPTOR sd = tap_compat::BuildCurrentUserMediumSd();
	SECURITY_ATTRIBUTES sa{};
	LPSECURITY_ATTRIBUTES psa = nullptr;
	if (sd)
	{
		sa.nLength = sizeof(sa);
		sa.lpSecurityDescriptor = sd;
		sa.bInheritHandle = FALSE;
		psa = &sa;
	}

	bool signaled = false;
	while (!m_PipeStop.load())
	{
		HANDLE pipe = CreateNamedPipeW(
			m_PipeName.c_str(),
			PIPE_ACCESS_DUPLEX,
			PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
			1,
			sizeof(TapPipeResponse) * 4,
			sizeof(TapPipeRequest) * 4,
			0,
			psa);

		if (!signaled && readyEvent)
		{
			SetEvent(readyEvent);
			signaled = true;
		}

		if (pipe == INVALID_HANDLE_VALUE)
		{
			Sleep(200);
			continue;
		}

		const BOOL connected = ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
		if (connected && !m_PipeStop.load())
		{
			for (;;)
			{
				TapPipeRequest req{};
				DWORD bytesRead = 0;
				if (!ReadFile(pipe, &req, sizeof(req), &bytesRead, nullptr) || bytesRead != sizeof(req))
				{
					break;
				}
				const TapPipeResponse resp = DispatchPipeRequest(req);
				DWORD bytesWritten = 0;
				WriteFile(pipe, &resp, sizeof(resp), &bytesWritten, nullptr);
				FlushFileBuffers(pipe);
			}
		}

		DisconnectNamedPipe(pipe);
		CloseHandle(pipe);
	}

	if (!signaled && readyEvent)
	{
		SetEvent(readyEvent);
	}
	if (sd)
	{
		LocalFree(sd);
	}
}

TapPipeResponse TaskbarAppearanceService::DispatchPipeRequest(const TapPipeRequest& req)
{
	TapPipeResponse resp{};
	if (req.magic != TAP_PIPE_MAGIC)
	{
		resp.hr = E_INVALIDARG;
		return resp;
	}
	if (req.version != TAP_API_VERSION)
	{
		resp.hr = HRESULT_FROM_WIN32(ERROR_PRODUCT_VERSION);
		return resp;
	}
	if (static_cast<TapCommand>(req.command) == TapCommand::GetVersion)
	{
		resp.hr = S_OK;
		resp.value = TAP_API_VERSION;
		return resp;
	}
	if (static_cast<TapCommand>(req.command) == TapCommand::WatchHostProcess)
	{
		resp.hr = RestoreAllTaskbarsToDefaultWhenProcessDies(req.arg0);
		return resp;
	}

	if (!m_XamlThreadQueue)
	{
		resp.hr = E_FAIL;
		return resp;
	}
	if (m_XamlThreadQueue.HasThreadAccess())
	{
		resp.hr = ExecuteCommandOnXamlThread(req);
		return resp;
	}

	struct PendingCall {
		HRESULT hr = E_FAIL;
		HANDLE done = nullptr;
		~PendingCall() noexcept {
			if (done) CloseHandle(done);
		}
	};
	auto call = std::make_shared<PendingCall>();
	call->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (!call->done)
	{
		resp.hr = HRESULT_FROM_WIN32(GetLastError());
		return resp;
	}

	const auto selfStrong = get_strong();
	const bool queued = m_XamlThreadQueue.TryEnqueue([selfStrong, req, call]() {
		call->hr = selfStrong->ExecuteCommandOnXamlThread(req);
		SetEvent(call->done);
	});
	if (!queued)
	{
		resp.hr = E_FAIL;
		return resp;
	}

	if (WaitForSingleObject(call->done, 3000) != WAIT_OBJECT_0)
	{
		resp.hr = HRESULT_FROM_WIN32(WAIT_TIMEOUT);
		return resp;
	}
	resp.hr = call->hr;
	return resp;
}

HRESULT TaskbarAppearanceService::ExecuteCommandOnXamlThread(const TapPipeRequest& req) try
{
	const HWND taskbar = reinterpret_cast<HWND>(static_cast<uintptr_t>(req.taskbarHwnd));
	switch (static_cast<TapCommand>(req.command))
	{
	case TapCommand::SetAppearance:
		return SetTaskbarAppearance(taskbar, static_cast<TapBrush>(req.arg0), req.colorAbgr);
	case TapCommand::SetBlur:
		return SetTaskbarBlur(taskbar, req.colorAbgr, req.blurAmount);
	case TapCommand::RestoreTaskbar:
		return ReturnTaskbarToDefaultAppearance(taskbar);
	case TapCommand::SetBorderVisibility:
		return SetTaskbarBorderVisibility(taskbar, req.arg0 != 0 ? TRUE : FALSE);
	case TapCommand::RestoreAll:
		return RestoreAllTaskbarsToDefault();
	default:
		return E_INVALIDARG;
	}
}
catch (...)
{
	return winrt::to_hresult();
}

HRESULT TaskbarAppearanceService::SetTaskbarAppearance(HWND taskbar, TapBrush brush, UINT color) try
{
	if (const auto info = GetTaskbarInfo(taskbar))
	{
		if (info->background.control && info->background.originalFill)
		{
			EnsureSubclass(taskbar);

			const winrt::Windows::UI::Color tint = tap_compat::ColorFromABGR(color);
			wux::Media::Brush newBrush = nullptr;
			if (brush == TapBrush::Acrylic)
			{
				wux::Media::AcrylicBrush acrylicBrush;
				acrylicBrush.BackgroundSource(wux::Media::AcrylicBackgroundSource::Backdrop);
				acrylicBrush.TintColor(tint);
				newBrush = std::move(acrylicBrush);
			}
			else if (brush == TapBrush::SolidColor)
			{
				wux::Media::SolidColorBrush solidBrush;
				solidBrush.Color(tint);
				newBrush = std::move(solidBrush);
			}

			info->background.control.Fill(newBrush);
		}
	}
	return S_OK;
}
catch (...)
{
	return winrt::to_hresult();
}

HRESULT TaskbarAppearanceService::SetTaskbarBlur(HWND taskbar, UINT color, FLOAT blurAmount) try
{
	if (const auto info = GetTaskbarInfo(taskbar))
	{
		if (info->background.control && info->background.originalFill)
		{
			EnsureSubclass(taskbar);

			const winrt::Windows::UI::Color tint = tap_compat::ColorFromABGR(color);
			const wfn::float4 tintHdr = {
				tint.R / 255.0f,
				tint.G / 255.0f,
				tint.B / 255.0f,
				tint.A / 255.0f
			};

			auto compositor = wuxh::ElementCompositionPreview::GetElementVisual(info->background.control).Compositor();
			info->background.control.Fill(winrt::make<XamlBlurBrush>(std::move(compositor), blurAmount, tintHdr));
		}
	}
	return S_OK;
}
catch (...)
{
	return winrt::to_hresult();
}

HRESULT TaskbarAppearanceService::ReturnTaskbarToDefaultAppearance(HWND taskbar) try
{
	if (const auto info = GetTaskbarInfo(taskbar))
	{
		RestoreDefaultControlFill(info->background);
	}
	return S_OK;
}
catch (...)
{
	return winrt::to_hresult();
}

HRESULT TaskbarAppearanceService::SetTaskbarBorderVisibility(HWND taskbar, BOOL visible) try
{
	if (const auto info = GetTaskbarInfo(taskbar))
	{
		if (visible)
		{
			RestoreDefaultControlFill(info->border);
		}
		else if (info->border.control && info->border.originalFill)
		{
			wux::Media::SolidColorBrush brush;
			brush.Opacity(0);
			info->border.control.Fill(brush);
		}
	}
	return S_OK;
}
catch (...)
{
	return winrt::to_hresult();
}

HRESULT TaskbarAppearanceService::RestoreAllTaskbarsToDefault() try
{
	for (const auto& [handle, info] : m_Taskbars)
	{
		RestoreDefaultControlFill(info.background);
		RestoreDefaultControlFill(info.border);
	}
	return S_OK;
}
catch (...)
{
	return winrt::to_hresult();
}

HRESULT TaskbarAppearanceService::RestoreAllTaskbarsToDefaultWhenProcessDies(DWORD pid)
{
	if (m_Process)
	{
		if (GetProcessId(m_Process.get()) == pid)
		{
			return S_OK;
		}
		// Replace watch target cleanly when FuyuKit restarts without Explorer restarting.
		if (HANDLE oldWait = m_WaitHandle.release())
		{
			UnregisterWaitEx(oldWait, INVALID_HANDLE_VALUE);
		}
		m_Process.reset();
	}

	m_Process.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
	if (!m_Process) [[unlikely]]
	{
		return HRESULT_FROM_WIN32(GetLastError());
	}

	if (!RegisterWaitForSingleObject(m_WaitHandle.put(), m_Process.get(), ProcessWaitCallback, this, INFINITE, WT_EXECUTEONLYONCE))
	{
		m_Process.reset();
		return HRESULT_FROM_WIN32(GetLastError());
	}
	return S_OK;
}

void TaskbarAppearanceService::RegisterTaskbar(InstanceHandle frameHandle, HWND window)
{
	m_Taskbars.insert_or_assign(frameHandle, TaskbarInfo{ {}, {}, window });
}

void TaskbarAppearanceService::RegisterTaskbarBackground(InstanceHandle frameHandle, wux::Shapes::Shape element)
{
	if (const auto it = m_Taskbars.find(frameHandle); it != m_Taskbars.end())
	{
		it->second.background.control = element;
		it->second.background.fillChangedToken = element.RegisterPropertyChangedCallback(
			wux::Shapes::Shape::FillProperty(), { get_weak(), &TaskbarAppearanceService::OnTaskbarBackgroundUpdated });
		it->second.background.originalFill = element.Fill();
	}
}

void TaskbarAppearanceService::RegisterTaskbarBorder(InstanceHandle frameHandle, wux::Shapes::Shape element)
{
	if (const auto it = m_Taskbars.find(frameHandle); it != m_Taskbars.end())
	{
		it->second.border.control = element;
		it->second.border.fillChangedToken = element.RegisterPropertyChangedCallback(
			wux::Shapes::Shape::FillProperty(), { get_weak(), &TaskbarAppearanceService::OnTaskbarBorderUpdated });
		it->second.border.originalFill = element.Fill();
	}
}

void TaskbarAppearanceService::UnregisterTaskbar(InstanceHandle frameHandle)
{
	if (auto it = m_Taskbars.find(frameHandle); it != m_Taskbars.end())
	{
		const auto fillProperty = wux::Shapes::Shape::FillProperty();
		if (it->second.background.fillChangedToken != 0)
		{
			it->second.background.control.UnregisterPropertyChangedCallback(fillProperty, it->second.background.fillChangedToken);
		}
		if (it->second.border.fillChangedToken != 0)
		{
			it->second.border.control.UnregisterPropertyChangedCallback(fillProperty, it->second.border.fillChangedToken);
		}
		m_Taskbars.erase(it);
	}
}

TaskbarAppearanceService::~TaskbarAppearanceService()
{
	StopPipeServer();
	if (m_WaitHandle.get())
	{
		UnregisterWaitEx(m_WaitHandle.get(), INVALID_HANDLE_VALUE);
		m_WaitHandle.release();
	}
	m_Process.reset();
	RestoreAllTaskbarsToDefault();
}

winrt::fire_and_forget TaskbarAppearanceService::OnProcessDied()
{
	if (HANDLE oldWait = m_WaitHandle.release())
	{
		UnregisterWaitEx(oldWait, nullptr);
	}
	m_Process.reset();

	const auto self_weak = get_weak();
	const auto queue = m_XamlThreadQueue;
	co_await tap_compat::ResumeForeground(queue);

	if (queue && !queue.HasThreadAccess())
	{
		co_return;
	}
	if (const auto self = self_weak.get())
	{
		self->RestoreAllTaskbarsToDefault();
	}
}

std::optional<TaskbarAppearanceService::TaskbarInfo> TaskbarAppearanceService::GetTaskbarInfo(HWND taskbar) noexcept
{
	for (const auto& [handle, info] : m_Taskbars)
	{
		if (info.window && GetAncestor(info.window, GA_PARENT) == taskbar)
		{
			return info;
		}
	}
	return std::nullopt;
}

void TaskbarAppearanceService::OnTaskbarBackgroundUpdated(const wux::DependencyObject& sender, const wux::DependencyProperty&)
{
	for (auto& [handle, info] : m_Taskbars)
	{
		if (sender == info.background.control && !info.background.originalFill)
		{
			info.background.originalFill = info.background.control.Fill();
		}
	}
}

void TaskbarAppearanceService::OnTaskbarBorderUpdated(const wux::DependencyObject& sender, const wux::DependencyProperty&)
{
	for (auto& [handle, info] : m_Taskbars)
	{
		if (sender == info.border.control && !info.border.originalFill)
		{
			info.border.originalFill = info.border.control.Fill();
		}
	}
}

void TaskbarAppearanceService::RestoreDefaultControlFill(const ControlInfo<wux::Shapes::Shape>& info)
{
	if (info.control && info.originalFill)
	{
		info.control.Fill(info.originalFill);
	}
}

void TaskbarAppearanceService::ProcessWaitCallback(void* parameter, BOOLEAN)
{
	static_cast<TaskbarAppearanceService*>(parameter)->OnProcessDied();
}

void TaskbarAppearanceService::EnsureSubclass(HWND taskbar)
{
	if (!m_SubclassedWindows.contains(taskbar))
	{
		if (SetWindowSubclass(taskbar, TaskbarSubclassProc, reinterpret_cast<UINT_PTR>(taskbar), reinterpret_cast<DWORD_PTR>(this)))
		{
			m_SubclassedWindows.insert(taskbar);
		}
	}
}

LRESULT TaskbarAppearanceService::TaskbarSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR dwRefData)
{
	switch (uMsg)
	{
	case WM_PAINT:
	{
		RECT rect{};
		if (GetClientRect(hWnd, &rect))
		{
			if (tap_compat::UniqueWindowDc dc{ GetDCEx(hWnd, nullptr, DCX_WINDOW | DCX_CACHE), hWnd })
			{
				FillRect(dc.get(), &rect, reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
			}
		}
		break;
	}

	case WM_NCDESTROY:
		reinterpret_cast<TaskbarAppearanceService*>(dwRefData)->m_SubclassedWindows.erase(hWnd);
		break;
	}

	return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}
