// Adapted from TranslucentTB (GPL-3.0, commit 62276f0d1b43be03ada0ae90063f2cb95a74c2f3)
#pragma once
#include <ocidl.h>
#include <xamlOM.h>
#include "tap_compat.hpp"
#include "visualtreewatcher.hpp"

class TAPSite : public winrt::implements<TAPSite, IObjectWithSite, winrt::non_agile>
{
public:
	static tap_compat::UniqueHandle GetReadyEvent(DWORD pid = GetCurrentProcessId(), HRESULT* outHr = nullptr) noexcept;
	static DWORD WINAPI Install(void* parameter);

private:
	HRESULT STDMETHODCALLTYPE SetSite(IUnknown* pUnkSite) override;
	HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** ppvSite) noexcept override;

	static winrt::weak_ref<VisualTreeWatcher> s_VisualTreeWatcher;

	winrt::com_ptr<IUnknown> site;
};
