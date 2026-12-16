// 문자열 도우미 (플랫폼 독립). wchar_t가 16비트(윈도우)든 32비트(Mac/Linux)든 동작한다.
#include "core/text_util.h"

#include <cstddef>
#include <cstdint>

namespace sm {

namespace {

constexpr uint32_t kReplacementChar = 0xFFFDu;
constexpr uint32_t kMaxCodePoint = 0x10FFFFu;

bool isHighSurrogate(uint32_t c) { return c >= 0xD800u && c <= 0xDBFFu; }
bool isLowSurrogate(uint32_t c) { return c >= 0xDC00u && c <= 0xDFFFu; }

// wchar_t 하나를 부호 없는 코드 단위로. 부호 있는 32비트 wchar_t의 음수는 큰 값이 되어 U+FFFD로 바뀐다.
uint32_t codeUnit(wchar_t c) { return static_cast<uint32_t>(c); }

// 유효한 코드 포인트 하나를 UTF-8로 덧붙인다
void appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

// 유효한 코드 포인트 하나를 wstring에 덧붙인다. 16비트 wchar_t에서는 BMP 밖 문자를 서로게이트 쌍으로.
void appendWide(std::wstring& out, uint32_t cp) {
    if constexpr (sizeof(wchar_t) == 2) {
        if (cp >= 0x10000u) {
            const uint32_t v = cp - 0x10000u;
            out.push_back(static_cast<wchar_t>(0xD800u + (v >> 10)));
            out.push_back(static_cast<wchar_t>(0xDC00u + (v & 0x3FFu)));
            return;
        }
    }
    out.push_back(static_cast<wchar_t>(cp));
}

bool isSpace(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; }

wchar_t asciiLower(wchar_t c) { return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c; }

// 10진수 문자열. width보다 짧으면 앞을 0으로 채우고, 길면 그대로 둔다
std::wstring zeroPadded(unsigned value, size_t width) {
    const std::wstring digits = std::to_wstring(value);
    if (digits.size() >= width) return digits;
    return std::wstring(width - digits.size(), L'0') + digits;
}

}  // namespace

std::string toUtf8(const std::wstring& w) {
    std::string out;
    out.reserve(w.size());
    const size_t n = w.size();
    for (size_t i = 0; i < n; ++i) {
        const uint32_t c = codeUnit(w[i]);
        if (isHighSurrogate(c)) {
            // 뒤에 낮은 서로게이트가 오면 둘을 합친다
            if (i + 1 < n) {
                const uint32_t c2 = codeUnit(w[i + 1]);
                if (isLowSurrogate(c2)) {
                    appendUtf8(out, 0x10000u + ((c - 0xD800u) << 10) + (c2 - 0xDC00u));
                    ++i;
                    continue;
                }
            }
            appendUtf8(out, kReplacementChar);
        } else if (isLowSurrogate(c) || c > kMaxCodePoint) {
            appendUtf8(out, kReplacementChar);
        } else {
            appendUtf8(out, c);
        }
    }
    return out;
}

std::wstring fromUtf8(const std::string& s) {
    std::wstring out;
    out.reserve(s.size());
    const size_t n = s.size();
    size_t i = 0;
    while (i < n) {
        const uint32_t b0 = static_cast<unsigned char>(s[i]);
        if (b0 < 0x80u) {
            appendWide(out, b0);
            ++i;
            continue;
        }
        // 첫 바이트로 길이와 둘째 바이트의 허용 범위를 정한다 (너무 긴 표현·서로게이트·U+10FFFF 초과 차단)
        uint32_t need = 0;
        uint32_t cp = 0;
        uint32_t lo = 0x80u;
        uint32_t hi = 0xBFu;
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            need = 1;
            cp = b0 & 0x1Fu;
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            need = 2;
            cp = b0 & 0x0Fu;
            if (b0 == 0xE0u) lo = 0xA0u;
            if (b0 == 0xEDu) hi = 0x9Fu;
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            need = 3;
            cp = b0 & 0x07u;
            if (b0 == 0xF0u) lo = 0x90u;
            if (b0 == 0xF4u) hi = 0x8Fu;
        } else {
            // 이어짐 바이트로 시작하거나 쓰지 않는 바이트(C0, C1, F5~FF)
            appendWide(out, kReplacementChar);
            ++i;
            continue;
        }
        ++i;
        bool ok = true;
        for (uint32_t k = 0; k < need; ++k) {
            if (i >= n) {
                ok = false;
                break;
            }
            const uint32_t b = static_cast<unsigned char>(s[i]);
            if (b < lo || b > hi) {
                ok = false;
                break;
            }
            cp = (cp << 6) | (b & 0x3Fu);
            lo = 0x80u;
            hi = 0xBFu;
            ++i;
        }
        // 잘못된 바이트열은 앞부분(maximal subpart)을 U+FFFD 하나로 바꾸고, 문제 바이트부터 다시 읽는다
        appendWide(out, ok ? cp : kReplacementChar);
    }
    return out;
}

bool equalsIgnoreCase(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (asciiLower(a[i]) != asciiLower(b[i])) return false;
    }
    return true;
}

std::wstring makeAutostartCommand(const std::wstring& exePath) { return L"\"" + exePath + L"\" --tray"; }

std::wstring extractExePath(const std::wstring& commandLine) {
    const size_t n = commandLine.size();
    size_t i = 0;
    while (i < n && isSpace(commandLine[i])) ++i;
    if (i >= n) return std::wstring();
    if (commandLine[i] == L'"') {
        // 따옴표 안이 경로다. 닫는 따옴표가 없으면 끝까지
        const size_t start = i + 1;
        const size_t end = commandLine.find(L'"', start);
        if (end == std::wstring::npos) return commandLine.substr(start);
        return commandLine.substr(start, end - start);
    }
    size_t end = i;
    while (end < n && !isSpace(commandLine[end])) ++end;
    return commandLine.substr(i, end - i);
}

std::wstring timestampedBackupPath(const std::wstring& iniPath, unsigned year, unsigned month, unsigned day,
                                   unsigned hour, unsigned minute, unsigned second) {
    return iniPath + L"." + zeroPadded(year, 4) + zeroPadded(month, 2) + zeroPadded(day, 2) + L"-" +
           zeroPadded(hour, 2) + zeroPadded(minute, 2) + zeroPadded(second, 2) + L".bak";
}

}  // namespace sm
