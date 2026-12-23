#include "core/utils/FontPreview.h"
#include "core/utils/WinUtils.h"
#include "parsers_rs/FuyuKitParsersFfi.h"

#include <windows.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <nlohmann/json.hpp>

using Microsoft::WRL::ComPtr;

namespace tools3000::core {

namespace {

constexpr size_t kMaxFontReadBytes = 32u * 1024u * 1024u;

bool readWholeFileBounded(const std::wstring& filePath, size_t maxBytes, std::vector<uint8_t>& out) {
    out.clear();
    HANDLE h = CreateFileW(
        filePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    struct Guard {
        HANDLE h;
        ~Guard() { CloseHandle(h); }
    } guard{h};

    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || static_cast<size_t>(sz.QuadPart) > maxBytes) {
        return false;
    }
    const size_t total = static_cast<size_t>(sz.QuadPart);
    out.resize(total);
    size_t offset = 0;
    while (offset < total) {
        const DWORD chunk = static_cast<DWORD>((std::min)(total - offset, static_cast<size_t>(1u << 20)));
        DWORD got = 0;
        if (!ReadFile(h, out.data() + offset, chunk, &got, nullptr) || got == 0) {
            out.clear();
            return false;
        }
        offset += got;
    }
    return true;
}

std::string readDWriteLocalizedString(IDWriteLocalizedStrings* strings) {
    if (!strings) return {};
    UINT32 count = strings->GetCount();
    if (count == 0) return {};

    UINT32 idx = 0;
    BOOL exists = FALSE;
    if (FAILED(strings->FindLocaleName(L"zh-CN", &idx, &exists)) || !exists) {
        if (FAILED(strings->FindLocaleName(L"en-US", &idx, &exists)) || !exists) {
            idx = 0;
        }
    }
    UINT32 len = 0;
    if (FAILED(strings->GetStringLength(idx, &len)) || len == 0) return {};
    std::wstring buf(len + 1, L'\0');
    if (FAILED(strings->GetString(idx, buf.data(), len + 1))) return {};
    buf.resize(len);
    return WinUtils::wstringToUtf8(buf);
}

void enrichWithDirectWrite(const std::vector<uint8_t>& bytes, FontPreviewInfo& out) {
    ComPtr<IDWriteFactory5> factory5;
    if (FAILED(DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory5),
            reinterpret_cast<IUnknown**>(factory5.GetAddressOf()))) || !factory5) {
        return;
    }

    ComPtr<IDWriteInMemoryFontFileLoader> loader;
    if (FAILED(factory5->CreateInMemoryFontFileLoader(&loader)) || !loader) return;
    if (FAILED(factory5->RegisterFontFileLoader(loader.Get()))) return;
    struct LoaderGuard {
        IDWriteFactory5* f;
        IDWriteFontFileLoader* l;
        ~LoaderGuard() { f->UnregisterFontFileLoader(l); }
    } loaderGuard{factory5.Get(), loader.Get()};

    ComPtr<IDWriteFontFile> fontFile;
    if (FAILED(loader->CreateInMemoryFontFileReference(
            factory5.Get(),
            bytes.data(),
            static_cast<UINT32>(bytes.size()),
            nullptr,
            &fontFile)) || !fontFile) {
        return;
    }

    BOOL isSupported = FALSE;
    DWRITE_FONT_FILE_TYPE fileType = DWRITE_FONT_FILE_TYPE_UNKNOWN;
    DWRITE_FONT_FACE_TYPE faceType = DWRITE_FONT_FACE_TYPE_UNKNOWN;
    UINT32 numFaces = 0;
    if (FAILED(fontFile->Analyze(&isSupported, &fileType, &faceType, &numFaces)) || !isSupported || numFaces == 0) {
        return;
    }

    out.ok = true;
    out.faceCount = numFaces;

    ComPtr<IDWriteFontSetBuilder1> builder;
    if (FAILED(factory5->CreateFontSetBuilder(&builder)) || !builder) return;
    if (FAILED(builder->AddFontFile(fontFile.Get()))) return;

    ComPtr<IDWriteFontSet> fontSet;
    if (FAILED(builder->CreateFontSet(&fontSet)) || !fontSet) return;
    const UINT32 setCount = fontSet->GetFontCount();
    if (setCount == 0) return;

    auto getPropStr = [&](UINT32 idx, DWRITE_FONT_PROPERTY_ID propId) -> std::string {
        ComPtr<IDWriteLocalizedStrings> str;
        BOOL exists = FALSE;
        if (SUCCEEDED(fontSet->GetPropertyValues(idx, propId, &exists, &str)) && exists && str) {
            return readDWriteLocalizedString(str.Get());
        }
        return {};
    };

    if (out.familyName.empty()) out.familyName = getPropStr(0, DWRITE_FONT_PROPERTY_ID_PREFERRED_FAMILY_NAME);
    if (out.familyName.empty()) out.familyName = getPropStr(0, DWRITE_FONT_PROPERTY_ID_WIN32_FAMILY_NAME);
    if (out.fullName.empty()) out.fullName = getPropStr(0, DWRITE_FONT_PROPERTY_ID_FULL_NAME);
    if (out.subfamilyName.empty()) out.subfamilyName = getPropStr(0, DWRITE_FONT_PROPERTY_ID_FACE_NAME);

    if (out.faceNames.empty() && setCount > 1) {
        for (UINT32 i = 0; i < setCount && i < 32; ++i) {
            std::string fn = getPropStr(i, DWRITE_FONT_PROPERTY_ID_FULL_NAME);
            if (fn.empty()) fn = getPropStr(i, DWRITE_FONT_PROPERTY_ID_PREFERRED_FAMILY_NAME);
            if (fn.empty()) fn = "Face #" + std::to_string(i + 1);
            out.faceNames.push_back(std::move(fn));
        }
    }

    ComPtr<IDWriteFontFaceReference> faceRef;
    if (SUCCEEDED(fontSet->GetFontFaceReference(0, &faceRef)) && faceRef) {
        ComPtr<IDWriteFontFace3> face3;
        if (SUCCEEDED(faceRef->CreateFontFace(&face3)) && face3) {
            if (out.designer.empty()) {
                ComPtr<IDWriteLocalizedStrings> designerStr;
                BOOL exists = FALSE;
                if (SUCCEEDED(face3->GetInformationalStrings(
                        DWRITE_INFORMATIONAL_STRING_DESIGNER, &designerStr, &exists)) &&
                    exists && designerStr) {
                    out.designer = readDWriteLocalizedString(designerStr.Get());
                }
            }
            if (out.glyphCount == 0) {
                out.glyphCount = face3->GetGlyphCount();
            }
            if (out.weightClass == 400) {
                out.weightClass = static_cast<uint32_t>(face3->GetWeight());
            }
            out.isItalic = out.isItalic || (face3->GetStyle() != DWRITE_FONT_STYLE_NORMAL);
            if (!out.hasCjkSupport) {
                const UINT32 testCp[2] = {0x6C38u, 0x4E2Du};
                UINT16 indices[2]{};
                if (SUCCEEDED(face3->GetGlyphIndices(testCp, 2, indices)) &&
                    (indices[0] != 0 || indices[1] != 0)) {
                    out.hasCjkSupport = true;
                }
            }
        }
    }
}

}  // namespace

FontPreviewInfo FontPreview::inspectFont(const std::wstring& filePath) {
    FontPreviewInfo info;
    std::vector<uint8_t> bytes;
    if (!readWholeFileBounded(filePath, kMaxFontReadBytes, bytes) || bytes.size() < 12) {
        return info;
    }

    if (char* jsonStr = fkp_font_inspect_json(bytes.data(), bytes.size())) {
        nlohmann::json j = nlohmann::json::parse(jsonStr, nullptr, false);
        fkp_free_string(jsonStr);
        if (!j.is_discarded() && j.is_object()) {
            info.ok = j.value("ok", false);
            info.format = j.value("format", std::string{});
            info.familyName = j.value("familyName", std::string{});
            info.subfamilyName = j.value("subfamilyName", std::string{});
            info.fullName = j.value("fullName", std::string{});
            info.version = j.value("version", std::string{});
            info.copyright = j.value("copyright", std::string{});
            info.designer = j.value("designer", std::string{});
            info.glyphCount = j.value("glyphCount", uint32_t{0});
            info.weightClass = j.value("weightClass", uint32_t{400});
            info.isItalic = j.value("isItalic", false);
            info.isVariable = j.value("isVariable", false);
            info.hasCjkSupport = j.value("hasCjkSupport", false);
            info.faceCount = j.value("faceCount", uint32_t{1});
            if (auto fn = j.find("faceNames"); fn != j.end() && fn->is_array()) {
                for (const auto& item : *fn) {
                    if (item.is_string()) info.faceNames.push_back(item.get<std::string>());
                }
            }
            if (auto ax = j.find("axes"); ax != j.end() && ax->is_array()) {
                for (const auto& item : *ax) {
                    if (!item.is_object()) continue;
                    FontAxisInfo a;
                    a.tag = item.value("tag", std::string{});
                    a.minValue = item.value("minValue", 0.0f);
                    a.defaultValue = item.value("defaultValue", 0.0f);
                    a.maxValue = item.value("maxValue", 0.0f);
                    info.axes.push_back(std::move(a));
                }
            }
        }
    }

    enrichWithDirectWrite(bytes, info);

    if (info.familyName.empty()) {
        std::filesystem::path p(filePath);
        info.familyName = WinUtils::wstringToUtf8(p.stem().wstring());
    }
    if (info.fullName.empty()) {
        info.fullName = info.familyName;
    }
    if (info.format.empty()) {
        const std::wstring ext = WinUtils::toLower(std::filesystem::path(filePath).extension().wstring());
        if (ext == L".woff2") info.format = "WOFF2";
        else if (ext == L".woff") info.format = "WOFF";
        else if (ext == L".otf") info.format = "OTF";
        else if (ext == L".ttc") info.format = "TTC";
        else info.format = "TTF";
    }
    return info;
}

bool FontPreview::extractStandaloneTtfFromTtc(const std::wstring& ttcPath,
                                              uint32_t faceIndex,
                                              std::vector<uint8_t>& outTtfBytes) {
    outTtfBytes.clear();
    std::vector<uint8_t> bytes;
    if (!readWholeFileBounded(ttcPath, kMaxFontReadBytes, bytes) || bytes.size() < 16) {
        return false;
    }
    uint8_t* ptr = nullptr;
    size_t len = 0;
    if (!fkp_font_extract_ttc_face(bytes.data(), bytes.size(), faceIndex, &ptr, &len) || !ptr || len == 0) {
        return false;
    }
    outTtfBytes.assign(ptr, ptr + len);
    fkp_free_bytes(ptr, len);
    return true;
}

}  // namespace tools3000::core
