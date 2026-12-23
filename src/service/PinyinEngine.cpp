#include "PinyinEngine.h"
#include "algo_rs/FuyuKitAlgoFfi.h"

namespace {

constexpr wchar_t asciiLowerWide(wchar_t ch) noexcept {
    return (ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch + (L'a' - L'A')) : ch;
}

std::wstring takeOwnedU16(uint16_t* ptr, size_t len) {
    if (!ptr || len == 0) {
        return {};
    }
    std::wstring out(reinterpret_cast<const wchar_t*>(ptr), len);
    fka_free_u16(ptr, len);
    return out;
}

}  // namespace

const char* PinyinEngine::LookupSyllableAscii(wchar_t ch) noexcept {
    return fka_pinyin_lookup_ascii(static_cast<uint16_t>(ch));
}

wchar_t PinyinEngine::GetFirstLetter(wchar_t ch) noexcept {
    if (ch <= 0x7F) {
        return asciiLowerWide(ch);
    }
    const char* py = LookupSyllableAscii(ch);
    if (py != nullptr && py[0] != '\0') {
        return static_cast<wchar_t>(static_cast<unsigned char>(py[0]));
    }
    return ch;
}

std::wstring PinyinEngine::GetCharPinyin(wchar_t ch) {
    if (ch <= 0x7F) {
        return std::wstring(1, asciiLowerWide(ch));
    }
    const char* py = LookupSyllableAscii(ch);
    if (py != nullptr) {
        std::wstring res;
        res.reserve(6);
        while (*py) {
            res.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*py++)));
        }
        return res;
    }
    return std::wstring(1, ch);
}

std::wstring PinyinEngine::GetInitials(std::wstring_view text) {
    if (text.empty()) return {};
    size_t outLen = 0;
    uint16_t* ptr = fka_pinyin_get_initials_raw(
        reinterpret_cast<const uint16_t*>(text.data()), text.size(), &outLen);
    return takeOwnedU16(ptr, outLen);
}

std::wstring PinyinEngine::GetFullPinyin(std::wstring_view text) {
    if (text.empty()) return {};
    size_t outLen = 0;
    uint16_t* ptr = fka_pinyin_get_full_raw(
        reinterpret_cast<const uint16_t*>(text.data()), text.size(), &outLen);
    return takeOwnedU16(ptr, outLen);
}

void PinyinEngine::BuildNormalizedPinyin(
    std::wstring_view text,
    std::string& scratchAsciiInitials,
    std::string& scratchAsciiFull,
    std::wstring& outInitials,
    std::wstring& outFull
) {
    scratchAsciiInitials.clear();
    scratchAsciiFull.clear();
    outInitials.clear();
    outFull.clear();
    if (text.empty()) return;

    uint16_t* initPtr = nullptr;
    uint16_t* fullPtr = nullptr;
    size_t initLen = 0;
    size_t fullLen = 0;
    if (fka_pinyin_build_both(
            reinterpret_cast<const uint16_t*>(text.data()),
            text.size(),
            &initPtr, &initLen,
            &fullPtr, &fullLen)) {
        outInitials = takeOwnedU16(initPtr, initLen);
        outFull = takeOwnedU16(fullPtr, fullLen);
    }
}

void PinyinEngine::BuildNormalizedInitials(
    std::wstring_view text,
    std::string& scratchAsciiInitials,
    std::wstring& outInitials
) {
    scratchAsciiInitials.clear();
    outInitials.clear();
    if (text.empty()) return;

    size_t initLen = 0;
    uint16_t* initPtr = fka_pinyin_build_initials(
        reinterpret_cast<const uint16_t*>(text.data()), text.size(), &initLen);
    outInitials = takeOwnedU16(initPtr, initLen);
}

void PinyinEngine::BuildNormalizedFull(
    std::wstring_view text,
    std::wstring& outFull
) {
    outFull.clear();
    if (text.empty()) return;

    size_t fullLen = 0;
    uint16_t* fullPtr = fka_pinyin_build_full(
        reinterpret_cast<const uint16_t*>(text.data()), text.size(), &fullLen);
    outFull = takeOwnedU16(fullPtr, fullLen);
}
