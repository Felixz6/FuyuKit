#include "core/utils/DesignAndCadPreview.h"
#include "core/utils/UiThreadJoin.h"
#include "core/utils/WinUtils.h"
#include "parsers_rs/FuyuKitParsersFfi.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#include <ole2.h>
#include <shobjidl_core.h>
#include <wincodec.h>
#include <nlohmann/json.hpp>

#ifdef _MSC_VER
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "windowscodecs.lib")
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tools3000::core {

namespace {

constexpr uint64_t kMaxPsdFullLoadBytes = 128ULL * 1024ULL * 1024ULL;
constexpr size_t kPsdFallbackPrefixBytes = 16ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxCdrArchiveBytes = 96ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxCadScanBytes = 64ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxDxfBytes = 64ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxMeshBytes = 96ULL * 1024ULL * 1024ULL;
constexpr size_t kMaxZipEntryUncompressedBytes = 32ULL * 1024ULL * 1024ULL;
constexpr double kPi = 3.14159265358979323846;

constexpr uint8_t kPngSignature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
constexpr uint8_t kDwgPreviewSentinel[16] = {
    0x1F, 0x25, 0x6D, 0x07, 0xD4, 0x36, 0x28, 0x28,
    0x9D, 0x57, 0xCA, 0x3F, 0x9D, 0x44, 0x10, 0x2B
};

// ── Endianness Safe Readers & Writers ────────────────────────────────────────

uint16_t readBe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]));
}

uint32_t readBe32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t readBe64(const uint8_t* p) noexcept {
    return (static_cast<uint64_t>(readBe32(p)) << 32) | static_cast<uint64_t>(readBe32(p + 4));
}

uint16_t readLe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t readLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

int32_t readLeI32(const uint8_t* p) noexcept {
    return static_cast<int32_t>(readLe32(p));
}

void appendBe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void writeLe16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void writeLe32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

std::string asciiToUpper(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    return out;
}

// ── Zero-Lock File Readers ───────────────────────────────────────────────────

bool readFileZeroLock(
    const std::wstring& filePath,
    uint64_t maxFullBytes,
    size_t fallbackPrefixBytes,
    std::vector<uint8_t>& outBytes,
    uint64_t* outActualFileSize = nullptr,
    bool* outTruncatedPrefix = nullptr) {
    outBytes.clear();
    if (outActualFileSize) *outActualFileSize = 0;
    if (outTruncatedPrefix) *outTruncatedPrefix = false;

    HANDLE hFile = CreateFileW(
        filePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0) {
        CloseHandle(hFile);
        return false;
    }

    const uint64_t totalFileBytes = static_cast<uint64_t>(fileSize.QuadPart);
    if (outActualFileSize) *outActualFileSize = totalFileBytes;

    size_t targetRead = 0;
    if (totalFileBytes <= maxFullBytes) {
        targetRead = static_cast<size_t>(totalFileBytes);
    } else if (fallbackPrefixBytes > 0) {
        targetRead = (std::min<size_t>)(fallbackPrefixBytes, static_cast<size_t>(totalFileBytes));
        if (outTruncatedPrefix) *outTruncatedPrefix = true;
    } else {
        CloseHandle(hFile);
        return false;
    }

    outBytes.resize(targetRead);
    size_t offset = 0;
    while (offset < targetRead) {
        const DWORD chunk = static_cast<DWORD>((std::min<size_t>)(targetRead - offset, 1024 * 1024));
        DWORD bytesRead = 0;
        if (!ReadFile(hFile, outBytes.data() + offset, chunk, &bytesRead, nullptr) || bytesRead == 0) {
            break;
        }
        offset += bytesRead;
    }
    CloseHandle(hFile);

    if (offset == 0) {
        outBytes.clear();
        return false;
    }
    outBytes.resize(offset);
    return true;
}

// ── Base64 & Pure In-Memory PNG / DIB Encoders ───────────────────────────────

std::string encodeBase64DataUri(std::string_view mimePrefix, const uint8_t* data, size_t len) {
    if (!data || len == 0 || len > 64ULL * 1024ULL * 1024ULL) return {};
    DWORD b64Chars = 0;
    if (!CryptBinaryToStringA(
            data,
            static_cast<DWORD>(len),
            CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
            nullptr,
            &b64Chars) || b64Chars == 0) {
        return {};
    }
    std::string out;
    out.resize(mimePrefix.size() + b64Chars);
    std::memcpy(out.data(), mimePrefix.data(), mimePrefix.size());
    DWORD written = b64Chars;
    if (!CryptBinaryToStringA(
            data,
            static_cast<DWORD>(len),
            CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
            out.data() + mimePrefix.size(),
            &written)) {
        return {};
    }
    out.resize(mimePrefix.size() + written);
    while (!out.empty() && out.back() == '\0') {
        out.pop_back();
    }
    return out;
}

bool encodeRgbaToPngBytes(const uint8_t* rgba, uint32_t width, uint32_t height, std::vector<uint8_t>& outPng) {
    outPng.clear();
    if (!rgba || width == 0 || height == 0 || width > 8192 || height > 8192) {
        return false;
    }
    const size_t rgbaLen = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    uint8_t* ptr = nullptr;
    size_t len = 0;
    if (!fkp_encode_rgba_to_png(rgba, rgbaLen, width, height, &ptr, &len) || !ptr || len == 0) {
        return false;
    }
    outPng.assign(ptr, ptr + len);
    fkp_free_bytes(ptr, len);
    return true;
}

std::string encodeRgbaToPngDataUri(const uint8_t* rgba, uint32_t width, uint32_t height) {
    std::vector<uint8_t> png;
    if (!encodeRgbaToPngBytes(rgba, width, height, png)) {
        return {};
    }
    return encodeBase64DataUri("data:image/png;base64,", png.data(), png.size());
}

bool parsePngDimensions(const uint8_t* data, size_t len, uint32_t& outW, uint32_t& outH) noexcept {
    return fkp_png_dimensions(data, len, &outW, &outH) != 0;
}

bool decodeBase64Raw(std::string_view b64, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    if (b64.empty()) return false;
    DWORD outLen = 0;
    if (!CryptStringToBinaryA(
            b64.data(), static_cast<DWORD>(b64.size()),
            CRYPT_STRING_BASE64, nullptr, &outLen, nullptr, nullptr) || outLen == 0) {
        return false;
    }
    outBytes.resize(outLen);
    if (!CryptStringToBinaryA(
            b64.data(), static_cast<DWORD>(b64.size()),
            CRYPT_STRING_BASE64, outBytes.data(), &outLen, nullptr, nullptr)) {
        outBytes.clear();
        return false;
    }
    outBytes.resize(outLen);
    return true;
}

bool wrapDibAsBmpAndConvertToDataUri(
    const uint8_t* rawData,
    size_t rawLen,
    std::string& outDataUri,
    uint32_t& outW,
    uint32_t& outH) {
    outDataUri.clear();
    outW = 0;
    outH = 0;
    if (!rawData || rawLen < 16) return false;

    const uint8_t* dibPtr = rawData;
    size_t dibLen = rawLen;
    uint32_t explicitPixelOffset = 0;

    if (rawLen >= 54 && rawData[0] == 'B' && rawData[1] == 'M') {
        explicitPixelOffset = readLe32(rawData + 10);
        dibPtr = rawData + 14;
        dibLen = rawLen - 14;
    }

    if (dibLen < 40) return false;
    const uint32_t biSize = readLe32(dibPtr);
    if (biSize != 40 && biSize != 52 && biSize != 56 && biSize != 108 && biSize != 124) {
        return false;
    }
    if (biSize > dibLen) return false;

    const int32_t rawW = readLeI32(dibPtr + 4);
    const int32_t rawH = readLeI32(dibPtr + 8);
    const uint16_t planes = readLe16(dibPtr + 12);
    const uint16_t bitCount = readLe16(dibPtr + 14);
    const uint32_t compression = readLe32(dibPtr + 16);
    const uint32_t clrUsed = readLe32(dibPtr + 32);

    if (rawW <= 0 || rawW > 16384 || rawH == 0 || rawH == (std::numeric_limits<int32_t>::min)()) {
        return false;
    }
    const bool topDown = (rawH < 0);
    const uint32_t absH = static_cast<uint32_t>(topDown ? -rawH : rawH);
    if (absH == 0 || absH > 16384 || planes != 1) {
        return false;
    }
    if (bitCount != 1 && bitCount != 4 && bitCount != 8 && bitCount != 16 && bitCount != 24 && bitCount != 32) {
        return false;
    }

    size_t paletteBytes = 0;
    if (bitCount <= 8) {
        const uint32_t maxColors = 1u << bitCount;
        const uint32_t count = (clrUsed > 0 && clrUsed <= maxColors) ? clrUsed : maxColors;
        paletteBytes = static_cast<size_t>(count) * 4u;
    } else if (compression == 3 /* BI_BITFIELDS */ && biSize == 40) {
        paletteBytes = 12u;
    } else if (compression == 6 /* BI_ALPHABITFIELDS */ && biSize == 40) {
        paletteBytes = 16u;
    }

    size_t dibPixelOffset = static_cast<size_t>(biSize) + paletteBytes;
    if (explicitPixelOffset >= 14 && static_cast<size_t>(explicitPixelOffset - 14) <= dibLen) {
        dibPixelOffset = static_cast<size_t>(explicitPixelOffset - 14);
    }
    if (dibPixelOffset > dibLen) {
        return false;
    }

    outW = static_cast<uint32_t>(rawW);
    outH = absH;

    // Fast lossless conversion to PNG for standard 8/24/32-bit uncompressed DIBs
    if (compression == 0 /* BI_RGB */ && (bitCount == 8 || bitCount == 24 || bitCount == 32)) {
        const size_t srcStride = ((static_cast<size_t>(outW) * bitCount + 31u) / 32u) * 4u;
        if (dibPixelOffset + srcStride * outH <= dibLen &&
            static_cast<uint64_t>(outW) * static_cast<uint64_t>(outH) <= 16777216ULL) {
            std::vector<uint8_t> rgba(static_cast<size_t>(outW) * outH * 4u, 255u);
            const uint8_t* palettePtr = dibPtr + biSize;
            const uint8_t* pixelBase = dibPtr + dibPixelOffset;
            bool anyNonZeroAlpha = false;

            for (uint32_t y = 0; y < outH; ++y) {
                const uint32_t srcY = topDown ? y : (outH - 1u - y);
                const uint8_t* srcRow = pixelBase + static_cast<size_t>(srcY) * srcStride;
                uint8_t* dstRow = rgba.data() + static_cast<size_t>(y) * outW * 4u;

                if (bitCount == 24) {
                    for (uint32_t x = 0; x < outW; ++x) {
                        dstRow[x * 4 + 0] = srcRow[x * 3 + 2];
                        dstRow[x * 4 + 1] = srcRow[x * 3 + 1];
                        dstRow[x * 4 + 2] = srcRow[x * 3 + 0];
                        dstRow[x * 4 + 3] = 255;
                    }
                } else if (bitCount == 32) {
                    for (uint32_t x = 0; x < outW; ++x) {
                        const uint8_t a = srcRow[x * 4 + 3];
                        if (a != 0) anyNonZeroAlpha = true;
                        dstRow[x * 4 + 0] = srcRow[x * 4 + 2];
                        dstRow[x * 4 + 1] = srcRow[x * 4 + 1];
                        dstRow[x * 4 + 2] = srcRow[x * 4 + 0];
                        dstRow[x * 4 + 3] = a;
                    }
                } else if (bitCount == 8) {
                    const size_t maxPalIdx = paletteBytes / 4u;
                    for (uint32_t x = 0; x < outW; ++x) {
                        const uint8_t idx = srcRow[x];
                        if (idx < maxPalIdx) {
                            dstRow[x * 4 + 0] = palettePtr[idx * 4 + 2];
                            dstRow[x * 4 + 1] = palettePtr[idx * 4 + 1];
                            dstRow[x * 4 + 2] = palettePtr[idx * 4 + 0];
                        } else {
                            dstRow[x * 4 + 0] = idx;
                            dstRow[x * 4 + 1] = idx;
                            dstRow[x * 4 + 2] = idx;
                        }
                        dstRow[x * 4 + 3] = 255;
                    }
                }
            }

            if (bitCount == 32 && !anyNonZeroAlpha) {
                for (size_t i = 3; i < rgba.size(); i += 4) {
                    rgba[i] = 255;
                }
            }

            outDataUri = encodeRgbaToPngDataUri(rgba.data(), outW, outH);
            if (!outDataUri.empty()) {
                return true;
            }
        }
    }

    // Fallback: assemble valid 14-byte BITMAPFILEHEADER + DIB as data:image/bmp;base64
    std::vector<uint8_t> bmpFile(14u + dibLen, 0);
    bmpFile[0] = 'B';
    bmpFile[1] = 'M';
    writeLe32(bmpFile.data() + 2, static_cast<uint32_t>(bmpFile.size()));
    writeLe32(bmpFile.data() + 10, static_cast<uint32_t>(14u + dibPixelOffset));
    std::memcpy(bmpFile.data() + 14, dibPtr, dibLen);
    outDataUri = encodeBase64DataUri("data:image/bmp;base64,", bmpFile.data(), bmpFile.size());
    return !outDataUri.empty();
}


// ── DXF String, MTEXT & ACI Color Helpers ────────────────────────────────────

void appendCodepointUtf8(uint32_t cp, std::string& out) {
    if (cp == 0 || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return;
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | ((cp >> 6) & 0x1Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | ((cp >> 12) & 0x0Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | ((cp >> 18) & 0x07u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

std::string decodeDxfBytesToUtf8(std::string_view raw, bool& outUsedGbk) {
    if (raw.empty()) return {};
    bool pureAscii = true;
    for (unsigned char c : raw) {
        if (c >= 0x80u) {
            pureAscii = false;
            break;
        }
    }
    std::string utf8;
    if (pureAscii) {
        utf8.assign(raw.data(), raw.size());
    } else {
        const int capLen = static_cast<int>((std::min<size_t>)(raw.size(), 1024 * 1024));
        const int utf8Wide = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), capLen, nullptr, 0);
        if (utf8Wide > 0) {
            utf8.assign(raw.data(), static_cast<size_t>(capLen));
        } else {
            outUsedGbk = true;
            const UINT cp = IsValidCodePage(936) ? 936u : CP_ACP;
            const int gbkWide = MultiByteToWideChar(cp, 0, raw.data(), capLen, nullptr, 0);
            if (gbkWide > 0) {
                std::wstring wide(static_cast<size_t>(gbkWide), L'\0');
                MultiByteToWideChar(cp, 0, raw.data(), capLen, wide.data(), gbkWide);
                utf8 = WinUtils::wstringToUtf8(wide);
            }
        }
    }

    // Decode AutoCAD \U+XXXX hex escapes & %%c / %%d / %%p engineering symbols
    if (utf8.find("\\U+") == std::string::npos && utf8.find("\\u+") == std::string::npos &&
        utf8.find("%%") == std::string::npos) {
        return utf8;
    }

    std::string decoded;
    decoded.reserve(utf8.size());
    for (size_t i = 0; i < utf8.size(); ) {
        if (i + 6 < utf8.size() && utf8[i] == '\\' && (utf8[i + 1] == 'U' || utf8[i + 1] == 'u') && utf8[i + 2] == '+') {
            uint32_t cp = 0;
            bool hexOk = true;
            for (size_t k = 0; k < 4; ++k) {
                const char h = utf8[i + 3 + k];
                uint32_t nib = 0;
                if (h >= '0' && h <= '9') nib = static_cast<uint32_t>(h - '0');
                else if (h >= 'a' && h <= 'f') nib = static_cast<uint32_t>(h - 'a' + 10);
                else if (h >= 'A' && h <= 'F') nib = static_cast<uint32_t>(h - 'A' + 10);
                else { hexOk = false; break; }
                cp = (cp << 4) | nib;
            }
            if (hexOk) {
                appendCodepointUtf8(cp, decoded);
                i += 7;
                continue;
            }
        }
        if (i + 2 < utf8.size() && utf8[i] == '%' && utf8[i + 1] == '%') {
            const char sym = static_cast<char>(std::tolower(static_cast<unsigned char>(utf8[i + 2])));
            if (sym == 'c') {
                appendCodepointUtf8(0x2300u, decoded); // Diameter symbol
                i += 3;
                continue;
            }
            if (sym == 'd') {
                appendCodepointUtf8(0x00B0u, decoded); // Degree symbol
                i += 3;
                continue;
            }
            if (sym == 'p') {
                appendCodepointUtf8(0x00B1u, decoded); // Plus-minus symbol
                i += 3;
                continue;
            }
            if (sym == 'u' || sym == 'o') {
                i += 3;
                continue;
            }
            if (sym == '%') {
                decoded.push_back('%');
                i += 3;
                continue;
            }
        }
        decoded.push_back(utf8[i++]);
    }
    return decoded;
}

std::string cleanDxfMText(std::string_view raw) {
    if (raw.empty()) return {};
    char* ptr = fkp_dxf_clean_mtext(raw.data(), raw.size());
    if (!ptr) return std::string(raw);
    std::string out(ptr);
    fkp_free_string(ptr);
    return out;
}

std::string aciColorToHex(int aci, bool& outAdaptiveDefault) {
    uint8_t adaptive = 0;
    char* ptr = fkp_dxf_aci_to_hex(aci, &adaptive);
    outAdaptiveDefault = (adaptive != 0);
    if (!ptr) return "#F8FAFC";
    std::string out(ptr);
    fkp_free_string(ptr);
    return out;
}

bool parseDoubleFast(std::string_view sv, double& outVal) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    if (sv.empty()) return false;
    if (sv.front() == '+') sv.remove_prefix(1);
    if (sv.empty()) return false;
    double v = 0.0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
    if (ec != std::errc{} || !std::isfinite(v)) return false;
    outVal = v;
    return true;
}

bool parseIntFast(std::string_view sv, int& outVal) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    if (sv.empty()) return false;
    if (sv.front() == '+') sv.remove_prefix(1);
    if (sv.empty()) return false;
    int v = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
    if (ec != std::errc{}) return false;
    outVal = v;
    return true;
}

void appendBulgeArcPoints(
    double x1,
    double y1,
    double x2,
    double y2,
    double bulge,
    std::vector<double>& outCoords) {
    const double dx = x2 - x1;
    const double dy = y2 - y1;
    const double chord = std::hypot(dx, dy);
    if (chord < 1e-9 || std::abs(bulge) < 1e-4 || std::abs(bulge) > 1e4) {
        outCoords.push_back(x2);
        outCoords.push_back(y2);
        return;
    }

    const double factor = (1.0 - bulge * bulge) / (4.0 * bulge);
    const double cx = 0.5 * (x1 + x2) - factor * dy;
    const double cy = 0.5 * (y1 + y2) + factor * dx;
    const double radius = std::hypot(x1 - cx, y1 - cy);
    const double startAng = std::atan2(y1 - cy, x1 - cx);
    const double sweep = 4.0 * std::atan(bulge);
    const int steps = std::clamp(static_cast<int>(std::ceil(std::abs(sweep) / (kPi / 12.0))), 4, 24);
    for (int s = 1; s <= steps; ++s) {
        const double ang = startAng + sweep * (static_cast<double>(s) / steps);
        outCoords.push_back(cx + radius * std::cos(ang));
        outCoords.push_back(cy + radius * std::sin(ang));
    }
}

} // namespace

// ── 1. Shell Thumbnail Helper (STA Isolated + Message Pump Timeout) ──────────

DesignImagePreviewResult DesignAndCadPreview::extractShellThumbnailPng(
    const std::wstring& filePath,
    uint32_t requestedSizePx,
    uint32_t timeoutMs) {
    DesignImagePreviewResult empty;
    if (filePath.empty()) return empty;

    const uint32_t clampedReq = std::clamp(requestedSizePx, 128u, 2560u);
    auto sharedRes = std::make_shared<DesignImagePreviewResult>();

    std::thread staWorker([sharedRes, filePath, clampedReq]() {
        const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const bool needUninit = SUCCEEDED(hrCo);

        IShellItem* pItem = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(filePath.c_str(), nullptr, IID_PPV_ARGS(&pItem))) && pItem) {
            IShellItemImageFactory* pFactory = nullptr;
            if (SUCCEEDED(pItem->QueryInterface(IID_PPV_ARGS(&pFactory))) && pFactory) {
                HBITMAP hBmp = nullptr;
                const SIZE sz = {static_cast<LONG>(clampedReq), static_cast<LONG>(clampedReq)};
                const HRESULT hrImg = pFactory->GetImage(
                    sz, SIIGBF_BIGGERSIZEOK | SIIGBF_THUMBNAILONLY, &hBmp);
                if (SUCCEEDED(hrImg) && hBmp) {
                    BITMAP bm{};
                    if (GetObjectW(hBmp, sizeof(bm), &bm) != 0 &&
                        bm.bmWidth > 0 && bm.bmHeight != 0 &&
                        bm.bmWidth <= 8192 && std::abs(bm.bmHeight) <= 8192) {
                        const uint32_t w = static_cast<uint32_t>(bm.bmWidth);
                        const uint32_t h = static_cast<uint32_t>(std::abs(bm.bmHeight));
                        BITMAPINFO bmi{};
                        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                        bmi.bmiHeader.biWidth = static_cast<LONG>(w);
                        bmi.bmiHeader.biHeight = -static_cast<LONG>(h); // top-down
                        bmi.bmiHeader.biPlanes = 1;
                        bmi.bmiHeader.biBitCount = 32;
                        bmi.bmiHeader.biCompression = BI_RGB;

                        std::vector<uint8_t> bgra(static_cast<size_t>(w) * h * 4u, 0);
                        HDC hdc = GetDC(nullptr);
                        if (hdc) {
                            const int lines = GetDIBits(
                                hdc, hBmp, 0, h, bgra.data(), &bmi, DIB_RGB_COLORS);
                            ReleaseDC(nullptr, hdc);
                            if (lines > 0) {
                                bool hasAlpha = false;
                                for (size_t i = 0; i < bgra.size(); i += 4) {
                                    std::swap(bgra[i], bgra[i + 2]); // BGRA -> RGBA
                                    if (bgra[i + 3] != 0) hasAlpha = true;
                                }
                                if (!hasAlpha) {
                                    for (size_t i = 3; i < bgra.size(); i += 4) {
                                        bgra[i] = 255;
                                    }
                                }
                                std::string uri = encodeRgbaToPngDataUri(bgra.data(), w, h);
                                if (!uri.empty()) {
                                    sharedRes->ok = true;
                                    sharedRes->isSnapshot = true;
                                    sharedRes->width = w;
                                    sharedRes->height = h;
                                    sharedRes->dataUri = std::move(uri);
                                    sharedRes->pageDataUris = {sharedRes->dataUri};
                                }
                            }
                        }
                    }
                    DeleteObject(hBmp);
                }
                pFactory->Release();
            }
            pItem->Release();
        }

        if (needUninit) {
            CoUninitialize();
        }
    });

    if (joinWorkerWhilePumpingSentMessages(staWorker, timeoutMs)) {
        return std::move(*sharedRes);
    }
    return empty;
}

// ── 2. Adobe Photoshop (.psd / .psb) Rust Zero-Lock Decoder ──────────────────

DesignImagePreviewResult DesignAndCadPreview::extractPsdPreview(
    const std::wstring& filePath,
    uint32_t maxDimensionPx,
    bool allowShellFallback) {
    DesignImagePreviewResult result;
    std::vector<uint8_t> raw;
    uint64_t actualFileBytes = 0;
    bool prefixOnly = false;
    if (!readFileZeroLock(filePath, kMaxPsdFullLoadBytes, kPsdFallbackPrefixBytes, raw, &actualFileBytes, &prefixOnly)) {
        return result;
    }

    uint32_t tw = 0, th = 0;
    if (char* jsonStr = fkp_psd_preview_json(raw.data(), raw.size(), maxDimensionPx, prefixOnly ? 1 : 0)) {
        nlohmann::json j = nlohmann::json::parse(jsonStr, nullptr, false);
        fkp_free_string(jsonStr);
        if (!j.is_discarded() && j.is_object()) {
            result.ok = j.value("ok", false);
            result.isSnapshot = j.value("isSnapshot", false);
            result.width = j.value("width", uint32_t{0});
            result.height = j.value("height", uint32_t{0});
            tw = j.value("thumbWidth", uint32_t{0});
            th = j.value("thumbHeight", uint32_t{0});
            result.layerCount = j.value("layerCount", uint32_t{0});
            result.formatLabel = j.value("formatLabel", std::string{});
            result.metaSummary = j.value("metaSummary", std::string{});
            std::string uri = j.value("dataUri", std::string{});
            if (!uri.empty()) {
                result.dataUri = std::move(uri);
                result.pageDataUris = {result.dataUri};
            }
        }
    }

    if ((!result.ok || result.isSnapshot) && allowShellFallback) {
        auto shellThumb = extractShellThumbnailPng(filePath, 1600);
        if (shellThumb.ok &&
            (static_cast<uint64_t>(shellThumb.width) * shellThumb.height > static_cast<uint64_t>(tw) * th)) {
            result.ok = true;
            result.isSnapshot = true;
            result.dataUri = std::move(shellThumb.dataUri);
            result.pageDataUris = {result.dataUri};
        }
    }

    return result;
}

// ── 3. CorelDRAW (.cdr) Multi-Version Rust Zero-Lock Preview ─────────────────

DesignImagePreviewResult DesignAndCadPreview::extractCdrPreview(
    const std::wstring& filePath,
    bool allowShellFallback) {
    DesignImagePreviewResult result;
    result.formatLabel = "CorelDRAW";

    std::vector<uint8_t> raw;
    if (!readFileZeroLock(filePath, kMaxCdrArchiveBytes, 0, raw)) {
        if (allowShellFallback) {
            auto shell = extractShellThumbnailPng(filePath, 1600);
            if (shell.ok) {
                shell.formatLabel = "CorelDRAW";
                shell.metaSummary = "CorelDRAW · " + std::to_string(shell.width) + "×" + std::to_string(shell.height);
                return shell;
            }
        }
        return result;
    }

    if (raw.size() >= 4 && raw[0] == 'P' && raw[1] == 'K') {
        if (char* jsonStr = fkp_cdr_zip_extract_images_json(raw.data(), raw.size())) {
            nlohmann::json j = nlohmann::json::parse(jsonStr, nullptr, false);
            fkp_free_string(jsonStr);
            if (!j.is_discarded() && j.is_object()) {
                if (auto pages = j.find("pages"); pages != j.end() && pages->is_array()) {
                    std::vector<uint8_t> bytes;
                    for (const auto& p : *pages) {
                        if (!p.is_object()) continue;
                        const std::string b64 = p.value("b64", std::string{});
                        if (b64.empty()) continue;
                        uint32_t w = 0, h = 0;
                        std::string uri;
                        if (decodeBase64Raw(b64, bytes) && bytes.size() >= 16) {
                            if (parsePngDimensions(bytes.data(), bytes.size(), w, h)) {
                                uri = "data:image/png;base64," + b64;
                            } else {
                                wrapDibAsBmpAndConvertToDataUri(bytes.data(), bytes.size(), uri, w, h);
                            }
                        }
                        if (!uri.empty()) {
                            if (result.pageDataUris.empty()) {
                                result.width = w;
                                result.height = h;
                                result.dataUri = uri;
                            }
                            result.pageDataUris.push_back(std::move(uri));
                        }
                    }
                }
            }
        }
        if (!result.pageDataUris.empty()) {
            result.ok = true;
            result.metaSummary = "CorelDRAW (ZIP)";
            if (result.width > 0 && result.height > 0) {
                result.metaSummary += " · " + std::to_string(result.width) + "×" + std::to_string(result.height);
            }
            if (result.pageDataUris.size() > 1) {
                result.metaSummary += " · " + std::to_string(result.pageDataUris.size()) + " pages";
            }
        }
    } else {
        size_t dispOff = 0, dispLen = 0;
        if (fkp_cdr_riff_find_disp(raw.data(), raw.size(), &dispOff, &dispLen) &&
            dispOff + dispLen <= raw.size()) {
            const uint8_t* dispPtr = raw.data() + dispOff;
            for (size_t shift : {size_t(4), size_t(0), size_t(8), size_t(12)}) {
                std::string uri;
                uint32_t w = 0, h = 0;
                if (shift + 40 <= dispLen &&
                    wrapDibAsBmpAndConvertToDataUri(dispPtr + shift, dispLen - shift, uri, w, h)) {
                    result.ok = true;
                    result.isSnapshot = true;
                    result.width = w;
                    result.height = h;
                    result.dataUri = std::move(uri);
                    result.pageDataUris = {result.dataUri};
                    result.metaSummary = "CorelDRAW (RIFF) · " + std::to_string(w) + "×" + std::to_string(h);
                    break;
                }
            }
        }
    }

    if (allowShellFallback && (!result.ok || ((std::max)(result.width, result.height) < 320 && result.pageDataUris.size() <= 1))) {
        auto shell = extractShellThumbnailPng(filePath, 1600);
        if (shell.ok &&
            (static_cast<uint64_t>(shell.width) * shell.height >
             static_cast<uint64_t>(result.width) * result.height)) {
            result.ok = true;
            result.isSnapshot = true;
            result.width = shell.width;
            result.height = shell.height;
            result.dataUri = std::move(shell.dataUri);
            result.pageDataUris = {result.dataUri};
            result.metaSummary = "CorelDRAW · " + std::to_string(shell.width) + "×" + std::to_string(shell.height);
        }
    }

    return result;
}

// ── 4. AutoCAD / TArch (.dwg), SolidWorks (.sldprt/.sldasm), SketchUp (.skp) ─

namespace {


DesignImagePreviewResult extractDwgHeaderSnapshot(const std::wstring& filePath) {
    DesignImagePreviewResult res;
    res.isSnapshot = true;

    HANDLE hFile = CreateFileW(
        filePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_RANDOM_ACCESS,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return res;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart < 32) {
        CloseHandle(hFile);
        return res;
    }
    const uint64_t totalFileSize = static_cast<uint64_t>(fileSize.QuadPart);

    uint8_t header[64] = {};
    DWORD headerRead = 0;
    if (!ReadFile(hFile, header, static_cast<DWORD>((std::min<uint64_t>)(totalFileSize, sizeof(header))), &headerRead, nullptr) ||
        headerRead < 24 || header[0] != 'A' || header[1] != 'C') {
        CloseHandle(hFile);
        return res;
    }

    res.formatLabel = "AutoCAD DWG";
    res.metaSummary = res.formatLabel;

    const uint32_t imageSeeker = readLe32(header + 0x0D);
    uint64_t readStart = 0;
    size_t readLen = 0;
    if (imageSeeker >= 0x14 && imageSeeker + 24ULL < totalFileSize) {
        readStart = imageSeeker;
        readLen = static_cast<size_t>((std::min<uint64_t>)(totalFileSize - imageSeeker, 4ULL * 1024ULL * 1024ULL));
    } else {
        readStart = 0;
        readLen = static_cast<size_t>((std::min<uint64_t>)(totalFileSize, 1024ULL * 1024ULL));
    }

    std::vector<uint8_t> previewBuf(readLen);
    LARGE_INTEGER seekPos{};
    seekPos.QuadPart = static_cast<LONGLONG>(readStart);
    DWORD bytesRead = 0;
    const bool seekOk = SetFilePointerEx(hFile, seekPos, nullptr, FILE_BEGIN) != FALSE &&
                        ReadFile(hFile, previewBuf.data(), static_cast<DWORD>(readLen), &bytesRead, nullptr);
    CloseHandle(hFile); // Immediate zero-lock release!

    if (!seekOk || bytesRead < 30) {
        return res;
    }
    previewBuf.resize(bytesRead);

    char* dirJson = fkp_dwg_parse_preview_dir_json(header, headerRead, previewBuf.data(), previewBuf.size(), readStart);
    if (!dirJson) {
        return res;
    }
    nlohmann::json j = nlohmann::json::parse(dirJson, nullptr, false);
    fkp_free_string(dirJson);
    if (j.is_discarded() || !j.is_object()) {
        return res;
    }
    res.formatLabel = j.value("formatLabel", res.formatLabel);
    res.metaSummary = res.formatLabel;

    uint64_t bestPixels = 0;
    if (auto arr = j.find("entries"); arr != j.end() && arr->is_array()) {
        for (const auto& item : *arr) {
            const uint8_t code = static_cast<uint8_t>(item.value("code", 0));
            const size_t localOffset = item.value("offset", size_t{0});
            const size_t entrySize = item.value("size", size_t{0});
            if (entrySize < 16 || localOffset + entrySize > previewBuf.size()) continue;

            const uint8_t* imgPtr = previewBuf.data() + localOffset;
            uint32_t w = 0, h = 0;
            std::string uri;

            if (parsePngDimensions(imgPtr, entrySize, w, h)) {
                uri = encodeBase64DataUri("data:image/png;base64,", imgPtr, entrySize);
            } else if (code == 2 || code == 3 || code == 6) {
                wrapDibAsBmpAndConvertToDataUri(imgPtr, entrySize, uri, w, h);
            }

            const uint64_t area = static_cast<uint64_t>(w) * h;
            if (!uri.empty() && area >= bestPixels) {
                bestPixels = area;
                res.ok = true;
                res.width = w;
                res.height = h;
                res.dataUri = std::move(uri);
                res.pageDataUris = {res.dataUri};
            }
        }
    }

    if (res.ok && res.width > 0 && res.height > 0) {
        res.metaSummary = res.formatLabel + " · " + std::to_string(res.width) + "×" + std::to_string(res.height);
    }
    return res;
}

DesignImagePreviewResult scanBestEmbeddedPngSnapshot(
    const std::wstring& filePath,
    std::string_view formatLabel) {
    DesignImagePreviewResult res;
    res.isSnapshot = true;
    res.formatLabel = std::string(formatLabel);
    res.metaSummary = res.formatLabel;

    std::vector<uint8_t> raw;
    uint64_t actualBytes = 0;
    bool prefixOnly = false;
    if (!readFileZeroLock(filePath, kMaxCadScanBytes, static_cast<size_t>(kMaxCadScanBytes), raw, &actualBytes, &prefixOnly)) {
        return res;
    }

    size_t bestOff = 0, bestLen = 0;
    uint32_t bestW = 0, bestH = 0;
    if (fkp_png_scan_best(raw.data(), raw.size(), &bestOff, &bestLen, &bestW, &bestH) &&
        bestOff + bestLen <= raw.size()) {
        std::string uri = encodeBase64DataUri("data:image/png;base64,", raw.data() + bestOff, bestLen);
        if (!uri.empty()) {
            res.ok = true;
            res.width = bestW;
            res.height = bestH;
            res.dataUri = std::move(uri);
            res.pageDataUris = {res.dataUri};
            res.metaSummary = res.formatLabel + " · " + std::to_string(bestW) + "×" + std::to_string(bestH);
        }
    }
    return res;
}

DesignImagePreviewResult extractDosEpsTiffPreview(const std::wstring& filePath) {
    DesignImagePreviewResult res;
    res.isSnapshot = true;
    res.formatLabel = "EPS";
    res.metaSummary = "EPS";

    std::vector<uint8_t> raw;
    if (!readFileZeroLock(filePath, 16ULL * 1024ULL * 1024ULL, 16ULL * 1024ULL * 1024ULL, raw) || raw.size() < 30) {
        return res;
    }
    // DOS EPS Binary File Header magic: C5 D0 D3 C6
    if (raw[0] != 0xC5 || raw[1] != 0xD0 || raw[2] != 0xD3 || raw[3] != 0xC6) {
        return res;
    }
    const uint32_t tiffOffset = readLe32(raw.data() + 20);
    const uint32_t tiffLength = readLe32(raw.data() + 24);
    if (tiffOffset == 0 || tiffLength < 16 || static_cast<uint64_t>(tiffOffset) + tiffLength > raw.size()) {
        return res;
    }

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool needUninit = SUCCEEDED(hrCo);

    IWICImagingFactory* pFactory = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pFactory))) && pFactory) {
        IWICStream* pStream = nullptr;
        if (SUCCEEDED(pFactory->CreateStream(&pStream)) && pStream) {
            if (SUCCEEDED(pStream->InitializeFromMemory(raw.data() + tiffOffset, tiffLength))) {
                IWICBitmapDecoder* pDecoder = nullptr;
                if (SUCCEEDED(pFactory->CreateDecoderFromStream(pStream, nullptr, WICDecodeMetadataCacheOnDemand, &pDecoder)) && pDecoder) {
                    IWICBitmapFrameDecode* pFrame = nullptr;
                    if (SUCCEEDED(pDecoder->GetFrame(0, &pFrame)) && pFrame) {
                        UINT w = 0, h = 0;
                        if (SUCCEEDED(pFrame->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 4096 && h <= 4096) {
                            IWICFormatConverter* pConv = nullptr;
                            if (SUCCEEDED(pFactory->CreateFormatConverter(&pConv)) && pConv) {
                                if (SUCCEEDED(pConv->Initialize(
                                        pFrame, GUID_WICPixelFormat32bppRGBA,
                                        WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                                    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
                                    if (SUCCEEDED(pConv->CopyPixels(nullptr, w * 4u, static_cast<UINT>(rgba.size()), rgba.data()))) {
                                        std::string uri = encodeRgbaToPngDataUri(rgba.data(), w, h);
                                        if (!uri.empty()) {
                                            res.ok = true;
                                            res.width = w;
                                            res.height = h;
                                            res.dataUri = std::move(uri);
                                            res.pageDataUris = {res.dataUri};
                                            res.metaSummary = "EPS · " + std::to_string(w) + "×" + std::to_string(h);
                                        }
                                    }
                                }
                                pConv->Release();
                            }
                        }
                        pFrame->Release();
                    }
                    pDecoder->Release();
                }
            }
            pStream->Release();
        }
        pFactory->Release();
    }

    if (needUninit) CoUninitialize();
    return res;
}

} // namespace

DesignImagePreviewResult DesignAndCadPreview::extractCadOr3dSnapshotPreview(
    const std::wstring& filePath,
    const std::string& lowerExt,
    bool allowShellFallback) {
    DesignImagePreviewResult res;

    if (lowerExt == "dwg") {
        res = extractDwgHeaderSnapshot(filePath);
    } else if (lowerExt == "sldprt") {
        res = scanBestEmbeddedPngSnapshot(filePath, "SolidWorks Part");
    } else if (lowerExt == "sldasm") {
        res = scanBestEmbeddedPngSnapshot(filePath, "SolidWorks Assembly");
    } else if (lowerExt == "skp") {
        res = scanBestEmbeddedPngSnapshot(filePath, "SketchUp Model");
    } else if (lowerExt == "eps" || lowerExt == "ai") {
        res = extractDosEpsTiffPreview(filePath);
        if (res.formatLabel.empty()) {
            res.formatLabel = (lowerExt == "ai") ? "Illustrator" : "EPS";
        }
    } else {
        res.formatLabel = asciiToUpper(lowerExt);
    }

    if (allowShellFallback && (!res.ok || (std::max)(res.width, res.height) < 320)) {
        auto shell = extractShellThumbnailPng(filePath, 1600);
        if (shell.ok &&
            (static_cast<uint64_t>(shell.width) * shell.height >
             static_cast<uint64_t>(res.width) * res.height)) {
            const std::string keepLabel = res.formatLabel.empty() ? asciiToUpper(lowerExt) : res.formatLabel;
            res.ok = true;
            res.isSnapshot = true;
            res.width = shell.width;
            res.height = shell.height;
            res.formatLabel = keepLabel;
            res.metaSummary = keepLabel + " · " + std::to_string(shell.width) + "×" + std::to_string(shell.height);
            res.dataUri = std::move(shell.dataUri);
            res.pageDataUris = {res.dataUri};
        }
    }

    return res;
}

// ── 5. AutoCAD .dxf Interactive Vector Parser (UTF-8 & GBK Zero-Garble) ──────

DxfVectorPreviewResult DesignAndCadPreview::extractDxfVectorPreview(
    const std::wstring& filePath,
    size_t maxEntities) {
    DxfVectorPreviewResult result;
    std::vector<uint8_t> raw;
    uint64_t actualBytes = 0;
    bool prefixOnly = false;
    if (!readFileZeroLock(filePath, kMaxDxfBytes, static_cast<size_t>(kMaxDxfBytes), raw, &actualBytes, &prefixOnly)) {
        return result;
    }
    if (prefixOnly) {
        result.truncated = true;
    }

    // Split lines view-wise without allocating per line
    std::vector<std::string_view> lines;
    lines.reserve(raw.size() / 12u + 16u);
    size_t lineStart = 0;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\n') {
            size_t len = i - lineStart;
            if (len > 0 && raw[lineStart + len - 1] == '\r') --len;
            lines.emplace_back(reinterpret_cast<const char*>(raw.data() + lineStart), len);
            lineStart = i + 1;
        }
    }
    if (lineStart < raw.size()) {
        size_t len = raw.size() - lineStart;
        if (len > 0 && raw[lineStart + len - 1] == '\r') --len;
        lines.emplace_back(reinterpret_cast<const char*>(raw.data() + lineStart), len);
    }

    // Align to first valid integer group code line (usually 0 or 999)
    size_t pairIdx = 0;
    for (size_t k = 0; k < (std::min<size_t>)(lines.size(), 8u); ++k) {
        int probeCode = -1;
        if (parseIntFast(lines[k], probeCode) && (probeCode == 0 || probeCode == 999)) {
            pairIdx = k;
            break;
        }
    }

    bool usedGbk = false;
    std::unordered_map<std::string, int> layerAciTable;
    std::unordered_map<std::string, size_t> layerIndexByName;

    enum class DxfSection { None, Tables, Entities, Other };
    DxfSection currentSection = DxfSection::None;
    bool pendingSectionName = false;
    bool inLayerTableRecord = false;
    std::string curTableLayerName;
    int curTableLayerAci = 7;

    struct ActiveEntity {
        std::string type;
        std::string layer = "0";
        int aciColor = 256; // 256 = BYLAYER
        int flags70 = 0;
        double x1 = 0.0, y1 = 0.0;
        double x2 = 0.0, y2 = 0.0;
        bool hasX2 = false, hasY2 = false;
        double radius = 0.0;
        double startAng = 0.0;
        double endAng = 360.0;
        double height40 = 2.5;
        double rot50 = 0.0;
        bool hasRot50 = false;
        std::string textAcc;
        std::string textTail;
        // LWPOLYLINE vertices & bulges
        std::vector<std::pair<double, double>> lwPts;
        std::vector<double> lwBulges;
        bool lwHasPendingX = false;
        double lwPendingX = 0.0;
    };

    ActiveEntity ent;
    bool hasActiveEnt = false;
    bool inClassicPolyline = false;
    ActiveEntity polyParent;
    std::vector<std::pair<double, double>> polyVertices;
    std::vector<double> polyBulges;

    double minX = (std::numeric_limits<double>::infinity)();
    double minY = (std::numeric_limits<double>::infinity)();
    double maxX = -(std::numeric_limits<double>::infinity)();
    double maxY = -(std::numeric_limits<double>::infinity)();

    auto expandBounds = [&](double x, double y) {
        if (!std::isfinite(x) || !std::isfinite(y) || std::abs(x) > 1e11 || std::abs(y) > 1e11) return;
        if (x < minX) minX = x;
        if (y < minY) minY = y;
        if (x > maxX) maxX = x;
        if (y > maxY) maxY = y;
    };

    auto registerAndResolveColor = [&](const std::string& layerName, int entAci, std::string& outHex, bool& outAdaptive) {
        const std::string safeLayer = layerName.empty() ? "0" : layerName;
        int effectiveAci = entAci;
        if (effectiveAci == 256 || effectiveAci == 0) {
            auto it = layerAciTable.find(safeLayer);
            effectiveAci = (it != layerAciTable.end()) ? it->second : 7;
        }
        outHex = aciColorToHex(effectiveAci, outAdaptive);

        auto idxIt = layerIndexByName.find(safeLayer);
        if (idxIt == layerIndexByName.end()) {
            bool layerAdaptive = true;
            int layerDefAci = 7;
            auto tblIt = layerAciTable.find(safeLayer);
            if (tblIt != layerAciTable.end()) layerDefAci = tblIt->second;
            std::string layerHex = aciColorToHex(layerDefAci, layerAdaptive);

            layerIndexByName[safeLayer] = result.layers.size();
            result.layers.push_back(DxfLayerInfo{safeLayer, std::move(layerHex), layerAdaptive, 1u});
        } else {
            result.layers[idxIt->second].entityCount += 1u;
        }
    };

    auto pushPrimitive = [&](DxfEntityPrimitive&& prim) {
        ++result.totalEntities;
        if (result.entities.size() < maxEntities) {
            result.entities.push_back(std::move(prim));
        } else {
            result.truncated = true;
        }
    };

    auto flushEntity = [&]() {
        if (!hasActiveEnt) return;
        hasActiveEnt = false;

        if (ent.lwHasPendingX) {
            ent.lwPts.emplace_back(ent.lwPendingX, 0.0);
            ent.lwBulges.push_back(0.0);
            ent.lwHasPendingX = false;
        }

        if (ent.type == "POLYLINE") {
            inClassicPolyline = true;
            polyParent = ent;
            polyVertices.clear();
            polyBulges.clear();
            return;
        }
        if (ent.type == "VERTEX") {
            if (inClassicPolyline && (ent.flags70 & 16) == 0) {
                polyVertices.emplace_back(ent.x1, ent.y1);
                polyBulges.push_back(0.0);
            }
            return;
        }
        if (ent.type == "SEQEND") {
            if (inClassicPolyline && polyVertices.size() >= 2) {
                DxfEntityPrimitive prim;
                prim.kind = DxfEntityKind::Polyline;
                prim.layer = polyParent.layer.empty() ? "0" : polyParent.layer;
                prim.closed = (polyParent.flags70 & 1) != 0;
                registerAndResolveColor(prim.layer, polyParent.aciColor, prim.colorHex, prim.adaptiveDefaultColor);
                prim.coords.reserve(polyVertices.size() * 2u);
                for (const auto& [vx, vy] : polyVertices) {
                    prim.coords.push_back(vx);
                    prim.coords.push_back(vy);
                    expandBounds(vx, vy);
                }
                pushPrimitive(std::move(prim));
            }
            inClassicPolyline = false;
            polyVertices.clear();
            polyBulges.clear();
            return;
        }

        if (ent.type == "LINE") {
            DxfEntityPrimitive prim;
            prim.kind = DxfEntityKind::Line;
            prim.layer = ent.layer.empty() ? "0" : ent.layer;
            registerAndResolveColor(prim.layer, ent.aciColor, prim.colorHex, prim.adaptiveDefaultColor);
            prim.coords = {ent.x1, ent.y1, ent.x2, ent.y2};
            expandBounds(ent.x1, ent.y1);
            expandBounds(ent.x2, ent.y2);
            pushPrimitive(std::move(prim));
        } else if (ent.type == "LWPOLYLINE" || ent.type == "SPLINE") {
            if (ent.lwPts.size() >= 2) {
                DxfEntityPrimitive prim;
                prim.kind = DxfEntityKind::Polyline;
                prim.layer = ent.layer.empty() ? "0" : ent.layer;
                const bool closed = (ent.flags70 & 1) != 0;
                prim.closed = closed;
                registerAndResolveColor(prim.layer, ent.aciColor, prim.colorHex, prim.adaptiveDefaultColor);

                prim.coords.reserve(ent.lwPts.size() * 4u);
                prim.coords.push_back(ent.lwPts[0].first);
                prim.coords.push_back(ent.lwPts[0].second);
                for (size_t k = 0; k + 1 < ent.lwPts.size(); ++k) {
                    const double b = (k < ent.lwBulges.size()) ? ent.lwBulges[k] : 0.0;
                    appendBulgeArcPoints(
                        ent.lwPts[k].first, ent.lwPts[k].second,
                        ent.lwPts[k + 1].first, ent.lwPts[k + 1].second,
                        b, prim.coords);
                }
                if (closed && ent.lwPts.size() >= 2) {
                    const size_t last = ent.lwPts.size() - 1;
                    const double b = (last < ent.lwBulges.size()) ? ent.lwBulges[last] : 0.0;
                    if (std::abs(b) > 1e-4) {
                        appendBulgeArcPoints(
                            ent.lwPts[last].first, ent.lwPts[last].second,
                            ent.lwPts[0].first, ent.lwPts[0].second,
                            b, prim.coords);
                        prim.closed = false; // Explicitly closed via arc segment
                    }
                }
                for (size_t k = 0; k + 1 < prim.coords.size(); k += 2) {
                    expandBounds(prim.coords[k], prim.coords[k + 1]);
                }
                pushPrimitive(std::move(prim));
            }
        } else if (ent.type == "CIRCLE" && ent.radius > 1e-9) {
            DxfEntityPrimitive prim;
            prim.kind = DxfEntityKind::Circle;
            prim.layer = ent.layer.empty() ? "0" : ent.layer;
            registerAndResolveColor(prim.layer, ent.aciColor, prim.colorHex, prim.adaptiveDefaultColor);
            prim.coords = {ent.x1, ent.y1};
            prim.radius = ent.radius;
            expandBounds(ent.x1 - ent.radius, ent.y1 - ent.radius);
            expandBounds(ent.x1 + ent.radius, ent.y1 + ent.radius);
            pushPrimitive(std::move(prim));
        } else if (ent.type == "ARC" && ent.radius > 1e-9) {
            DxfEntityPrimitive prim;
            prim.kind = DxfEntityKind::Arc;
            prim.layer = ent.layer.empty() ? "0" : ent.layer;
            registerAndResolveColor(prim.layer, ent.aciColor, prim.colorHex, prim.adaptiveDefaultColor);
            prim.coords = {ent.x1, ent.y1};
            prim.radius = ent.radius;
            prim.startAngleDeg = ent.startAng;
            prim.endAngleDeg = ent.endAng;

            // Exact arc bounding box sampling
            double a0 = std::fmod(ent.startAng, 360.0);
            if (a0 < 0) a0 += 360.0;
            double a1 = std::fmod(ent.endAng, 360.0);
            if (a1 < 0) a1 += 360.0;
            double sweep = a1 - a0;
            if (sweep <= 1e-6) sweep += 360.0;
            for (int s = 0; s <= 16; ++s) {
                const double rad = (a0 + sweep * (s / 16.0)) * (kPi / 180.0);
                expandBounds(ent.x1 + ent.radius * std::cos(rad), ent.y1 + ent.radius * std::sin(rad));
            }
            pushPrimitive(std::move(prim));
        } else if (ent.type == "TEXT" || ent.type == "MTEXT") {
            std::string fullRaw = ent.textAcc + ent.textTail;
            if (ent.type == "MTEXT") {
                fullRaw = cleanDxfMText(fullRaw);
            }
            while (!fullRaw.empty() && (fullRaw.back() == '\r' || fullRaw.back() == '\n' || fullRaw.back() == ' ')) {
                fullRaw.pop_back();
            }
            if (!fullRaw.empty()) {
                DxfEntityPrimitive prim;
                prim.kind = DxfEntityKind::Text;
                prim.layer = ent.layer.empty() ? "0" : ent.layer;
                registerAndResolveColor(prim.layer, ent.aciColor, prim.colorHex, prim.adaptiveDefaultColor);
                prim.coords = {ent.x1, ent.y1};
                prim.textHeight = (ent.height40 > 1e-6) ? ent.height40 : 2.5;
                if (!ent.hasRot50 && ent.type == "MTEXT" && (ent.hasX2 || ent.hasY2) &&
                    std::hypot(ent.x2, ent.y2) > 1e-6) {
                    prim.rotationDeg = std::atan2(ent.y2, ent.x2) * (180.0 / kPi);
                } else {
                    prim.rotationDeg = ent.rot50;
                }
                prim.text = std::move(fullRaw);
                expandBounds(ent.x1, ent.y1);
                expandBounds(
                    ent.x1 + prim.textHeight * static_cast<double>((std::min<size_t>)(prim.text.size(), 24u)) * 0.55,
                    ent.y1 + prim.textHeight);
                pushPrimitive(std::move(prim));
            }
        }
    };

    for (; pairIdx + 1 < lines.size(); pairIdx += 2) {
        int code = -1;
        if (!parseIntFast(lines[pairIdx], code)) {
            continue;
        }
        std::string_view valView = lines[pairIdx + 1];
        std::string_view trimmedVal = valView;
        while (!trimmedVal.empty() && std::isspace(static_cast<unsigned char>(trimmedVal.front()))) trimmedVal.remove_prefix(1);
        while (!trimmedVal.empty() && std::isspace(static_cast<unsigned char>(trimmedVal.back()))) trimmedVal.remove_suffix(1);

        if (code == 0) {
            const std::string upperToken = asciiToUpper(trimmedVal);
            if (currentSection == DxfSection::Tables && inLayerTableRecord) {
                if (!curTableLayerName.empty()) {
                    layerAciTable[curTableLayerName] = curTableLayerAci;
                }
                inLayerTableRecord = false;
            }
            if (hasActiveEnt) {
                flushEntity();
            }

            if (upperToken == "SECTION") {
                pendingSectionName = true;
                continue;
            }
            if (upperToken == "ENDSEC") {
                currentSection = DxfSection::None;
                pendingSectionName = false;
                continue;
            }
            if (upperToken == "EOF") {
                break;
            }

            if (currentSection == DxfSection::Tables) {
                if (upperToken == "LAYER") {
                    inLayerTableRecord = true;
                    curTableLayerName.clear();
                    curTableLayerAci = 7;
                }
                continue;
            }

            // Support both standard ENTITIES section and minimal headerless DXF snippets
            if (currentSection == DxfSection::Entities || currentSection == DxfSection::None) {
                if (upperToken == "LINE" || upperToken == "LWPOLYLINE" || upperToken == "POLYLINE" ||
                    upperToken == "VERTEX" || upperToken == "SEQEND" || upperToken == "CIRCLE" ||
                    upperToken == "ARC" || upperToken == "TEXT" || upperToken == "MTEXT" ||
                    upperToken == "SPLINE") {
                    ent = ActiveEntity{};
                    ent.type = upperToken;
                    hasActiveEnt = true;
                }
            }
            continue;
        }

        if (pendingSectionName && code == 2) {
            pendingSectionName = false;
            const std::string secName = asciiToUpper(trimmedVal);
            if (secName == "TABLES") currentSection = DxfSection::Tables;
            else if (secName == "ENTITIES") currentSection = DxfSection::Entities;
            else currentSection = DxfSection::Other;
            continue;
        }

        if (currentSection == DxfSection::Tables && inLayerTableRecord) {
            if (code == 2) {
                curTableLayerName = decodeDxfBytesToUtf8(trimmedVal, usedGbk);
            } else if (code == 62) {
                parseIntFast(trimmedVal, curTableLayerAci);
            }
            continue;
        }

        if (!hasActiveEnt) continue;

        switch (code) {
            case 8:
                ent.layer = decodeDxfBytesToUtf8(trimmedVal, usedGbk);
                break;
            case 62:
                parseIntFast(trimmedVal, ent.aciColor);
                break;
            case 70:
                parseIntFast(trimmedVal, ent.flags70);
                break;
            case 10: {
                double v = 0.0;
                if (parseDoubleFast(trimmedVal, v)) {
                    if (ent.type == "LWPOLYLINE" || ent.type == "SPLINE") {
                        if (ent.lwHasPendingX) {
                            ent.lwPts.emplace_back(ent.lwPendingX, 0.0);
                            ent.lwBulges.push_back(0.0);
                        }
                        ent.lwPendingX = v;
                        ent.lwHasPendingX = true;
                    } else {
                        ent.x1 = v;
                    }
                }
                break;
            }
            case 20: {
                double v = 0.0;
                if (parseDoubleFast(trimmedVal, v)) {
                    if (ent.type == "LWPOLYLINE" || ent.type == "SPLINE") {
                        const double px = ent.lwHasPendingX ? ent.lwPendingX : 0.0;
                        ent.lwPts.emplace_back(px, v);
                        ent.lwBulges.push_back(0.0);
                        ent.lwHasPendingX = false;
                    } else {
                        ent.y1 = v;
                    }
                }
                break;
            }
            case 42: {
                if (ent.type == "LWPOLYLINE") {
                    double b = 0.0;
                    if (parseDoubleFast(trimmedVal, b) && !ent.lwBulges.empty()) {
                        ent.lwBulges.back() = b;
                    }
                }
                break;
            }
            case 11:
                if (parseDoubleFast(trimmedVal, ent.x2)) ent.hasX2 = true;
                break;
            case 21:
                if (parseDoubleFast(trimmedVal, ent.y2)) ent.hasY2 = true;
                break;
            case 40:
                if (ent.type == "CIRCLE" || ent.type == "ARC") {
                    parseDoubleFast(trimmedVal, ent.radius);
                } else if (ent.type == "TEXT" || ent.type == "MTEXT") {
                    parseDoubleFast(trimmedVal, ent.height40);
                }
                break;
            case 50:
                if (ent.type == "ARC") {
                    parseDoubleFast(trimmedVal, ent.startAng);
                } else if (ent.type == "TEXT" || ent.type == "MTEXT") {
                    if (parseDoubleFast(trimmedVal, ent.rot50)) ent.hasRot50 = true;
                }
                break;
            case 51:
                if (ent.type == "ARC") {
                    parseDoubleFast(trimmedVal, ent.endAng);
                }
                break;
            case 3:
                if (ent.type == "MTEXT") {
                    ent.textAcc += decodeDxfBytesToUtf8(valView, usedGbk);
                }
                break;
            case 1:
                if (ent.type == "TEXT" || ent.type == "MTEXT") {
                    ent.textTail = decodeDxfBytesToUtf8(valView, usedGbk);
                }
                break;
            default:
                break;
        }
    }

    if (hasActiveEnt) {
        flushEntity();
    }

    if (result.entities.empty()) {
        return result;
    }

    if (!std::isfinite(minX) || !std::isfinite(minY) || !std::isfinite(maxX) || !std::isfinite(maxY)) {
        minX = 0.0; minY = 0.0; maxX = 100.0; maxY = 100.0;
    }
    if (maxX - minX < 1e-6) { minX -= 5.0; maxX += 5.0; }
    if (maxY - minY < 1e-6) { minY -= 5.0; maxY += 5.0; }

    result.ok = true;
    result.encoding = usedGbk ? "GBK" : "UTF-8";
    result.bounds = {minX, minY, maxX, maxY};
    return result;
}

// ── 6. 3D Mesh (.stl Binary/ASCII & .obj) Rust Parser & Normalizer ──────────

Mesh3dPreviewResult DesignAndCadPreview::extract3dMeshPreview(
    const std::wstring& filePath,
    const std::string& lowerExt,
    size_t maxTriangles) {
    Mesh3dPreviewResult res;
    std::vector<uint8_t> raw;
    if (!readFileZeroLock(filePath, kMaxMeshBytes, 0, raw) || raw.size() < 12) {
        return res;
    }

    FkpMeshMeta meta{};
    float* posPtr = nullptr;
    size_t posLen = 0;
    if (!fkp_mesh_parse(raw.data(), raw.size(), lowerExt.c_str(), maxTriangles, &meta, &posPtr, &posLen)) {
        return res;
    }
    res.ok = meta.ok != 0;
    res.truncated = meta.truncated != 0;
    res.isBinary = meta.is_binary != 0;
    res.totalTriangles = meta.total_triangles;
    res.sampledTriangles = meta.sampled_triangles;
    res.dimensions = {meta.dim_x, meta.dim_y, meta.dim_z};
    switch (meta.format_code) {
        case 1: res.formatLabel = "STL (Binary)"; break;
        case 2: res.formatLabel = "STL (ASCII)"; break;
        case 3: res.formatLabel = "Wavefront OBJ"; break;
        default: break;
    }
    if (posPtr && posLen > 0) {
        res.positions.assign(posPtr, posPtr + posLen);
        fkp_free_floats(posPtr, posLen);
    }
    return res;
}

} // namespace tools3000::core
