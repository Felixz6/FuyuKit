// Adapted from TranslucentTB (GPL-3.0, commit 62276f0d1b43be03ada0ae90063f2cb95a74c2f3)
#pragma once
#include <atomic>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <xamlOM.h>
#include "tap_compat.hpp"
#include "tap_constants.hpp"
#pragma push_macro("GetCurrentTime")
#undef GetCurrentTime
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#pragma pop_macro("GetCurrentTime")

class TaskbarAppearanceService : public winrt::implements<TaskbarAppearanceService, ::IUnknown, winrt::non_agile>
{
public:
	TaskbarAppearanceService();

	TaskbarAppearanceService(const TaskbarAppearanceService&) = delete;
	TaskbarAppearanceService& operator=(const TaskbarAppearanceService&) = delete;
	TaskbarAppearanceService(TaskbarAppearanceService&&) = delete;
	TaskbarAppearanceService& operator=(TaskbarAppearanceService&&) = delete;

	HRESULT SetTaskbarAppearance(HWND taskbar, TapBrush brush, UINT color);
	HRESULT SetTaskbarBlur(HWND taskbar, UINT color, FLOAT blurAmount);
	HRESULT ReturnTaskbarToDefaultAppearance(HWND taskbar);
	HRESULT SetTaskbarBorderVisibility(HWND taskbar, BOOL visible);
	HRESULT RestoreAllTaskbarsToDefault();
	HRESULT RestoreAllTaskbarsToDefaultWhenProcessDies(DWORD pid);

	void RegisterTaskbar(InstanceHandle frameHandle, HWND window);
	void RegisterTaskbarBackground(InstanceHandle frameHandle, wux::Shapes::Shape element);
	void RegisterTaskbarBorder(InstanceHandle frameHandle, wux::Shapes::Shape element);
	void UnregisterTaskbar(InstanceHandle frameHandle);

	~TaskbarAppearanceService();

private:
	template<typename T>
	struct ControlInfo
	{
		T control = nullptr;
		wux::Media::Brush originalFill = nullptr;
		int64_t fillChangedToken = 0;
	};

	struct TaskbarInfo
	{
		ControlInfo<wux::Shapes::Shape> background, border;
		HWND window = nullptr;
	};

	void StartPipeServer();
	void StopPipeServer() noexcept;
	void PipeServerLoop(HANDLE readyEvent);
	TapPipeResponse DispatchPipeRequest(const TapPipeRequest& req);
	HRESULT ExecuteCommandOnXamlThread(const TapPipeRequest& req);

	winrt::fire_and_forget OnProcessDied();
	std::optional<TaskbarInfo> GetTaskbarInfo(HWND taskbar) noexcept;

	void OnTaskbarBackgroundUpdated(const wux::DependencyObject& sender, const wux::DependencyProperty& dp);
	void OnTaskbarBorderUpdated(const wux::DependencyObject& sender, const wux::DependencyProperty& dp);

	static void RestoreDefaultControlFill(const ControlInfo<wux::Shapes::Shape>& info);
	static void NTAPI ProcessWaitCallback(void* parameter, BOOLEAN timedOut);

	void EnsureSubclass(HWND taskbar);
	static LRESULT CALLBACK TaskbarSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, UINT_PTR uIdSubclass, DWORD_PTR dwRefData);

	std::unordered_map<InstanceHandle, TaskbarInfo> m_Taskbars;
	std::unordered_set<HWND> m_SubclassedWindows;

	winrt::Windows::System::DispatcherQueue m_XamlThreadQueue{ nullptr };

	tap_compat::UniqueHandle m_Process;
	tap_compat::UniqueWait m_WaitHandle;

	std::atomic<bool> m_PipeStop{ false };
	std::thread m_PipeThread;
	std::wstring m_PipeName;
};
