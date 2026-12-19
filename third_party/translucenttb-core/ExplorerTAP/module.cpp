// Adapted from TranslucentTB (GPL-3.0, commit 62276f0d1b43be03ada0ae90063f2cb95a74c2f3)
#include <combaseapi.h>
#include "tap_compat.hpp"
#include "tapsite.hpp"

_Use_decl_annotations_ STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) try
{
	if (!ppv)
	{
		return E_INVALIDARG;
	}
	if (rclsid == CLSID_TAPSite)
	{
		*ppv = nullptr;
		return winrt::make<tap_compat::SimpleFactory<TAPSite>>().as(riid, ppv);
	}
	return CLASS_E_CLASSNOTAVAILABLE;
}
catch (...)
{
	return winrt::to_hresult();
}
