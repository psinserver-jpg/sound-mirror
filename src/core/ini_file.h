#pragma once
// 아주 단순한 UTF-8 INI 파일 (플랫폼 독립)
// - [섹션] / 키=값 / ';' 또는 '#'로 시작하는 줄은 주석
// - 섹션과 키 이름은 ASCII 대소문자를 무시하고 찾는다
// - 키와 값의 앞뒤 공백은 지운다. 형식이 맞지 않는 줄은 무시한다
#include <string>
#include <vector>

namespace sm {

class IniFile {
public:
    // UTF-8 BOM으로 시작해도 된다. \n, \r\n 줄바꿈 모두 허용. 이전 내용은 지운다. 항상 true.
    bool parse(const std::string& utf8Text);

    // BOM 없는 UTF-8, 줄바꿈 "\r\n". 섹션·키 순서는 처음 들어온 순서를 따른다.
    std::string serialize() const;

    std::string get(const std::string& section, const std::string& key, const std::string& fallback) const;
    // 앞뒤 공백 뒤 정수가 아니면(부호 포함 10진수만) fallback
    int getInt(const std::string& section, const std::string& key, int fallback) const;
    // "1"/"true"/"yes" -> true, "0"/"false"/"no" -> false (대소문자 무시), 그 외 fallback
    bool getBool(const std::string& section, const std::string& key, bool fallback) const;

    // 값 안의 \r, \n은 공백으로 바꿔 저장한다. 있으면 덮어쓰고, 없으면 섹션 끝에 추가한다.
    void set(const std::string& section, const std::string& key, const std::string& value);
    void setInt(const std::string& section, const std::string& key, int value);
    void setBool(const std::string& section, const std::string& key, bool value);  // "1" / "0"

private:
    struct Entry {
        std::string key;
        std::string value;
    };
    struct Section {
        std::string name;
        std::vector<Entry> entries;
    };
    std::vector<Section> sections_;
};

}  // namespace sm
