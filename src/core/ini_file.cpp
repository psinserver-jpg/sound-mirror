// 아주 단순한 UTF-8 INI 파일 (플랫폼 독립)
#include "core/ini_file.h"

#include <cstddef>
#include <limits>
#include <utility>

namespace sm {

namespace {

// ASCII 공백만 본다. UTF-8 바이트(음수 char)를 std::isspace에 넘기면 미정의 동작이라 직접 비교한다.
bool isBlank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }

std::string trim(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && isBlank(s[b])) ++b;
    while (e > b && isBlank(s[e - 1])) --e;
    return s.substr(b, e - b);
}

char asciiLower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

std::string toLowerAscii(const std::string& s) {
    std::string out = s;
    for (char& c : out) c = asciiLower(c);
    return out;
}

// 섹션·키 이름 비교 (ASCII 대소문자 무시)
bool sameName(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (asciiLower(a[i]) != asciiLower(b[i])) return false;
    }
    return true;
}

// 한 줄에 들어가도록 \r, \n을 공백으로 바꾸고 앞뒤 공백을 지운다.
// 다시 읽었을 때와 같은 값이 메모리에도 남게 하려는 것이다.
std::string cleanText(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c == '\r' || c == '\n') c = ' ';
    }
    return trim(out);
}

// 앞뒤 공백을 지운 뒤 부호 있는 10진 정수만 받는다. int 범위를 넘으면 실패.
bool parseInt(const std::string& raw, int& out) {
    const std::string s = trim(raw);
    size_t i = 0;
    bool negative = false;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
        negative = s[i] == '-';
        ++i;
    }
    if (i >= s.size()) return false;
    // |INT_MIN|까지 받아 두고 부호를 붙인 뒤 범위를 본다
    const long long limit = static_cast<long long>(std::numeric_limits<int>::max()) + 1;
    long long v = 0;
    for (; i < s.size(); ++i) {
        const char c = s[i];
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
        if (v > limit) return false;
    }
    if (negative) v = -v;
    if (v < static_cast<long long>(std::numeric_limits<int>::min()) ||
        v > static_cast<long long>(std::numeric_limits<int>::max())) {
        return false;
    }
    out = static_cast<int>(v);
    return true;
}

}  // namespace

bool IniFile::parse(const std::string& utf8Text) {
    sections_.clear();
    const std::string& text = utf8Text;
    const size_t n = text.size();
    size_t pos = 0;
    // UTF-8 BOM(EF BB BF) 건너뛰기
    if (n >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        pos = 3;
    }
    std::string current;  // 지금 섹션 이름. 첫 섹션 머리 전의 키는 이름 없는 섹션("")에 넣는다
    while (pos < n) {
        // 한 줄: \r\n, \n, \r 어느 것이든 줄 끝으로 본다
        size_t end = pos;
        while (end < n && text[end] != '\r' && text[end] != '\n') ++end;
        const std::string line = trim(text.substr(pos, end - pos));
        pos = end;
        if (pos < n && text[pos] == '\r') ++pos;
        if (pos < n && text[pos] == '\n') ++pos;

        if (line.empty() || line[0] == ';' || line[0] == '#') continue;  // 빈 줄, 주석 줄
        if (line[0] == '[') {
            const size_t close = line.find(']');
            if (close == std::string::npos) continue;  // 형식이 맞지 않는 머리
            current = trim(line.substr(1, close - 1));
            // 키가 없는 섹션도 순서를 지키도록 지금 만들어 둔다
            bool exists = false;
            for (const Section& sec : sections_) {
                if (sameName(sec.name, current)) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                Section sec;
                sec.name = current;
                sections_.push_back(std::move(sec));
            }
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;  // '='이 없는 줄
        const std::string key = trim(line.substr(0, eq));
        if (key.empty()) continue;
        set(current, key, line.substr(eq + 1));  // 같은 키가 또 나오면 뒤의 값이 이긴다
    }
    return true;
}

std::string IniFile::serialize() const {
    std::string out;
    // 섹션 머리 전의 키(이름 없는 섹션)를 맨 앞에 쓴다. 그래야 다시 읽어도 같은 섹션에 들어간다
    for (const Section& sec : sections_) {
        if (!sec.name.empty()) continue;
        for (const Entry& e : sec.entries) out += e.key + "=" + e.value + "\r\n";
    }
    for (const Section& sec : sections_) {
        if (sec.name.empty()) continue;
        if (!out.empty()) out += "\r\n";  // 섹션 사이 빈 줄
        out += "[" + sec.name + "]\r\n";
        for (const Entry& e : sec.entries) out += e.key + "=" + e.value + "\r\n";
    }
    return out;
}

std::string IniFile::get(const std::string& section, const std::string& key,
                         const std::string& fallback) const {
    const std::string secName = cleanText(section);
    const std::string keyName = cleanText(key);
    for (const Section& sec : sections_) {
        if (!sameName(sec.name, secName)) continue;
        for (const Entry& e : sec.entries) {
            if (sameName(e.key, keyName)) return e.value;
        }
    }
    return fallback;
}

int IniFile::getInt(const std::string& section, const std::string& key, int fallback) const {
    int v = 0;
    return parseInt(get(section, key, std::string()), v) ? v : fallback;
}

bool IniFile::getBool(const std::string& section, const std::string& key, bool fallback) const {
    const std::string v = toLowerAscii(trim(get(section, key, std::string())));
    if (v == "1" || v == "true" || v == "yes") return true;
    if (v == "0" || v == "false" || v == "no") return false;
    return fallback;
}

void IniFile::set(const std::string& section, const std::string& key, const std::string& value) {
    const std::string secName = cleanText(section);
    const std::string keyName = cleanText(key);
    if (keyName.empty()) return;  // 빈 키는 다시 읽을 수 없으므로 저장하지 않는다
    std::string v = cleanText(value);
    for (Section& sec : sections_) {
        if (!sameName(sec.name, secName)) continue;
        for (Entry& e : sec.entries) {
            if (sameName(e.key, keyName)) {
                e.value = std::move(v);  // 있으면 덮어쓴다 (자리와 이름 표기는 그대로)
                return;
            }
        }
        sec.entries.push_back(Entry{keyName, std::move(v)});  // 없으면 섹션 끝에
        return;
    }
    Section sec;
    sec.name = secName;
    sec.entries.push_back(Entry{keyName, std::move(v)});
    sections_.push_back(std::move(sec));
}

void IniFile::setInt(const std::string& section, const std::string& key, int value) {
    set(section, key, std::to_string(value));
}

void IniFile::setBool(const std::string& section, const std::string& key, bool value) {
    set(section, key, value ? "1" : "0");
}

}  // namespace sm
