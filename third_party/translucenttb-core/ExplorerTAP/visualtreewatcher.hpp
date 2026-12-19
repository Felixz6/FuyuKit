// Adapted from TranslucentTB (GPL-3.0, commit 62276f0d1b43be03ada0ae90063f2cb95a74c2f3)
#pragma once
#include <string_view>
#include <unordered_set>
#include <xamlOM.h>
#include "tap_compat.hpp"
#pragma push_macro("GetCurrentTime")
#undef GetCurrentTime
#include <winrt/Windows.UI.Xaml.h>
#pragma pop_macro("GetCurrentTime")

#include "taskbarappearanceservice.hpp"

struct VisualTreeWatcher : winrt::implements<VisualTreeWatcher, IVisualTreeServiceCallback2, winrt::non_agile>
{
public:
	VisualTreeWatcher(winrt::com_ptr<IUnknown> site, tap_compat::UniqueHandle&& readyEvent);

	VisualTreeWatcher(const VisualTreeWatcher&) = delete;
	VisualTreeWatcher& operator=(const VisualTreeWatcher&) = delete;
	VisualTreeWatcher(VisualTreeWatcher&&) = delete;
	VisualTreeWatcher& operator=(VisualTreeWatcher&&) = delete;

private:
	HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation relation, VisualElement element, VisualMutationType mutationType) override;
	HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle element, VisualElementState elementState, LPCWSTR context) noexcept override;

	wux::FrameworkElement FindParent(std::wstring_view name, wux::FrameworkElement element);

	template<typename T>
	T FromHandle(InstanceHandle handle)
	{
		wf::IInspectable obj;
		winrt::check_hresult(m_XamlDiagnostics->GetIInspectableFromHandle(
			handle, reinterpret_cast<::IInspectable**>(winrt::put_abi(obj))));
		return obj.as<T>();
	}

	winrt::com_ptr<IXamlDiagnostics> m_XamlDiagnostics;
	winrt::com_ptr<TaskbarAppearanceService> m_AppearanceService;
	std::unordered_set<InstanceHandle> m_NonMatchingXamlSources;
	tap_compat::UniqueHandle m_ReadyEvent;
};
