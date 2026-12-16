// UTF-8 INI 읽기·쓰기(ini_file) 테스트
#include <string>

#include "core/ini_file.h"
#include "test_framework.h"

namespace {

// "캡쳐보드 (HDMI)"의 UTF-8 바이트
const char kTargetName[] = "\xEC\xBA\xA1\xEC\xB3\x90\xEB\xB3\xB4\xEB\x93\x9C (HDMI)";
const char kTargetId[] = "{0.0.0.00000000}.{abc}";

}  // namespace

SM_TEST(ini_roundtrip) {
    sm::IniFile a;
    a.set("SoundMirror", "TargetName", kTargetName);
    a.set("SoundMirror", "TargetId", kTargetId);
    a.setInt("SoundMirror", "Volume", 75);
    a.setBool("SoundMirror", "StartOnLaunch", false);
    a.setBool("SoundMirror", "FollowDefaultSource", true);
    const std::string text = a.serialize();
    CHECK(text.compare(0, 3, "\xEF\xBB\xBF") != 0);  // BOM 없음
    CHECK(text.find("\r\n") != std::string::npos);

    sm::IniFile b;
    CHECK(b.parse(text));
    CHECK_EQ(b.get("SoundMirror", "TargetName", ""), std::string(kTargetName));
    CHECK_EQ(b.get("SoundMirror", "TargetId", ""), std::string(kTargetId));
    CHECK_EQ(b.getInt("SoundMirror", "Volume", -1), 75);
    CHECK_EQ(b.getBool("SoundMirror", "StartOnLaunch", true), false);
    CHECK_EQ(b.getBool("SoundMirror", "FollowDefaultSource", false), true);
    CHECK_EQ(b.serialize(), text);

    // UTF-8 BOM으로 시작해도 읽힌다
    sm::IniFile c;
    CHECK(c.parse(std::string("\xEF\xBB\xBF") + text));
    CHECK_EQ(c.get("SoundMirror", "TargetName", ""), std::string(kTargetName));
    CHECK_EQ(c.getInt("SoundMirror", "Volume", -1), 75);

    // ';'·'#' 주석 줄은 무시한다 ("; 주석")
    sm::IniFile d;
    CHECK(d.parse("; \xEC\xA3\xBC\xEC\x84\x9D\n[SoundMirror]\n; Volume=10\n  # Volume=20\nVolume=30\n"));
    CHECK_EQ(d.getInt("SoundMirror", "Volume", -1), 30);
    CHECK_EQ(d.serialize(), std::string("[SoundMirror]\r\nVolume=30\r\n"));

    // 없는 키·섹션은 fallback
    CHECK_EQ(d.get("SoundMirror", "Missing", "fb"), std::string("fb"));
    CHECK_EQ(d.get("Other", "Volume", "fb"), std::string("fb"));
    CHECK_EQ(d.getInt("SoundMirror", "Missing", 7), 7);
    CHECK_EQ(d.getBool("SoundMirror", "Missing", true), true);

    // getInt: 숫자가 아니면 fallback
    d.set("SoundMirror", "Bad", "abc");
    CHECK_EQ(d.getInt("SoundMirror", "Bad", 42), 42);
}

SM_TEST(ini_serialize_format) {
    sm::IniFile ini;
    CHECK_EQ(ini.serialize(), std::string());
    ini.set("S", "A", "1");
    ini.set("T", "C", "y");
    ini.set("S", "B", "x");
    // 섹션·키는 처음 들어온 순서, 섹션 사이 빈 줄, 줄바꿈은 \r\n
    CHECK_EQ(ini.serialize(), std::string("[S]\r\nA=1\r\nB=x\r\n\r\n[T]\r\nC=y\r\n"));
    // 있는 키를 바꾸면 자리는 그대로
    ini.set("S", "A", "2");
    CHECK_EQ(ini.serialize(), std::string("[S]\r\nA=2\r\nB=x\r\n\r\n[T]\r\nC=y\r\n"));
}

SM_TEST(ini_names_ignore_case) {
    sm::IniFile ini;
    ini.set("SoundMirror", "Volume", "10");
    CHECK_EQ(ini.get("soundmirror", "VOLUME", ""), std::string("10"));
    ini.set("SOUNDMIRROR", "volume", "20");  // 덮어쓰기 (이름 표기는 처음 것을 유지)
    CHECK_EQ(ini.serialize(), std::string("[SoundMirror]\r\nVolume=20\r\n"));

    sm::IniFile p;
    p.parse("[S]\nA=1\n[T]\nX=9\n[s]\nB=2\na=3\n");  // 같은 섹션이 두 번 나오면 합친다
    CHECK_EQ(p.get("S", "A", ""), std::string("3"));
    CHECK_EQ(p.get("S", "B", ""), std::string("2"));
    CHECK_EQ(p.serialize(), std::string("[S]\r\nA=3\r\nB=2\r\n\r\n[T]\r\nX=9\r\n"));
}

SM_TEST(ini_set_replaces_newlines) {
    sm::IniFile ini;
    ini.set("S", "K", "a\r\nb\nc");
    CHECK_EQ(ini.get("S", "K", ""), std::string("a  b c"));
    CHECK_EQ(ini.serialize(), std::string("[S]\r\nK=a  b c\r\n"));
    // 앞뒤 공백은 저장하지 않는다 (다시 읽어도 값이 같게)
    ini.set("S", "K", "  v  \r\n");
    CHECK_EQ(ini.get("S", "K", ""), std::string("v"));
    // 빈 값도 값이다
    ini.set("S", "E", "");
    CHECK_EQ(ini.get("S", "E", "fb"), std::string());
    sm::IniFile back;
    back.parse(ini.serialize());
    CHECK_EQ(back.get("S", "E", "fb"), std::string());
    CHECK_EQ(back.get("S", "K", ""), std::string("v"));
}

SM_TEST(ini_parse_whitespace_and_malformed) {
    sm::IniFile ini;
    CHECK(ini.parse("  [ S ]  \n\t key  =  value with spaces \t\nnoequals\n=novalue\n\n[T]\nU = a=b\n"));
    CHECK_EQ(ini.get("S", "key", ""), std::string("value with spaces"));
    CHECK_EQ(ini.get("S", "noequals", "fb"), std::string("fb"));
    CHECK_EQ(ini.get("S", "", "fb"), std::string("fb"));
    CHECK_EQ(ini.get("T", "U", ""), std::string("a=b"));  // 첫 '='에서 나눈다
    // 값 안의 ';'·'#'은 주석이 아니다 (장치 이름에 쓰일 수 있다)
    ini.parse("[S]\nName=Speakers #2 ; HDMI\n");
    CHECK_EQ(ini.get("S", "Name", ""), std::string("Speakers #2 ; HDMI"));
}

SM_TEST(ini_line_endings) {
    sm::IniFile ini;
    ini.parse("[S]\nA=1\r\nB=2\rC=3\n\nD=4");  // \n, \r\n, \r 모두 줄바꿈. 마지막 줄은 줄바꿈 없음
    CHECK_EQ(ini.get("S", "A", ""), std::string("1"));
    CHECK_EQ(ini.get("S", "B", ""), std::string("2"));
    CHECK_EQ(ini.get("S", "C", ""), std::string("3"));
    CHECK_EQ(ini.get("S", "D", ""), std::string("4"));
}

SM_TEST(ini_parse_clears_previous) {
    sm::IniFile ini;
    ini.set("S", "A", "1");
    CHECK(ini.parse(""));
    CHECK_EQ(ini.get("S", "A", "fb"), std::string("fb"));
    CHECK_EQ(ini.serialize(), std::string());
    CHECK(ini.parse("\xEF\xBB\xBF"));  // BOM만 있어도 된다
    CHECK_EQ(ini.serialize(), std::string());
}

SM_TEST(ini_keys_before_section) {
    sm::IniFile ini;
    ini.parse("A=1\n[S]\nB=2\n");
    CHECK_EQ(ini.get("", "A", ""), std::string("1"));
    CHECK_EQ(ini.get("S", "B", ""), std::string("2"));
    CHECK_EQ(ini.get("S", "A", "fb"), std::string("fb"));
    // 섹션 머리 전의 키는 맨 앞에 써서, 다시 읽어도 같은 자리에 들어간다
    ini.set("", "Z", "9");
    const std::string text = ini.serialize();
    CHECK_EQ(text, std::string("A=1\r\nZ=9\r\n\r\n[S]\r\nB=2\r\n"));
    sm::IniFile back;
    back.parse(text);
    CHECK_EQ(back.get("", "Z", ""), std::string("9"));
    CHECK_EQ(back.get("S", "Z", "fb"), std::string("fb"));
}

SM_TEST(ini_get_int_parsing) {
    sm::IniFile ini;
    ini.parse(
        "[N]\nplus=+5\nminus=-12\nspaced=  7  \nmax=2147483647\nmin=-2147483648\nover=2147483648\n"
        "under=-2147483649\nhuge=99999999999999999999\nfrac=1.5\nempty=\ndouble=--1\nsign=+\nhex=0x10\n"
        "inner=1 2\nlead=007\n");
    CHECK_EQ(ini.getInt("N", "plus", 0), 5);
    CHECK_EQ(ini.getInt("N", "minus", 0), -12);
    CHECK_EQ(ini.getInt("N", "spaced", 0), 7);
    CHECK_EQ(ini.getInt("N", "max", 0), 2147483647);
    CHECK_EQ(ini.getInt("N", "min", 0), -2147483647 - 1);
    CHECK_EQ(ini.getInt("N", "over", -1), -1);
    CHECK_EQ(ini.getInt("N", "under", -1), -1);
    CHECK_EQ(ini.getInt("N", "huge", -1), -1);
    CHECK_EQ(ini.getInt("N", "frac", -1), -1);
    CHECK_EQ(ini.getInt("N", "empty", -1), -1);
    CHECK_EQ(ini.getInt("N", "double", -1), -1);
    CHECK_EQ(ini.getInt("N", "sign", -1), -1);
    CHECK_EQ(ini.getInt("N", "hex", -1), -1);
    CHECK_EQ(ini.getInt("N", "inner", -1), -1);
    CHECK_EQ(ini.getInt("N", "lead", -1), 7);

    ini.setInt("N", "set", -2147483647 - 1);
    CHECK_EQ(ini.get("N", "set", ""), std::string("-2147483648"));
    CHECK_EQ(ini.getInt("N", "set", 0), -2147483647 - 1);
}

SM_TEST(ini_get_bool_parsing) {
    sm::IniFile ini;
    ini.parse("[B]\na=1\nb=TRUE\nc=Yes\nd=0\ne=False\nf=NO\ng=maybe\nh=\ni=2\n");
    CHECK_EQ(ini.getBool("B", "a", false), true);
    CHECK_EQ(ini.getBool("B", "b", false), true);
    CHECK_EQ(ini.getBool("B", "c", false), true);
    CHECK_EQ(ini.getBool("B", "d", true), false);
    CHECK_EQ(ini.getBool("B", "e", true), false);
    CHECK_EQ(ini.getBool("B", "f", true), false);
    CHECK_EQ(ini.getBool("B", "g", true), true);
    CHECK_EQ(ini.getBool("B", "g", false), false);
    CHECK_EQ(ini.getBool("B", "h", true), true);
    CHECK_EQ(ini.getBool("B", "i", false), false);

    ini.setBool("B", "x", true);
    ini.setBool("B", "y", false);
    CHECK_EQ(ini.get("B", "x", ""), std::string("1"));
    CHECK_EQ(ini.get("B", "y", ""), std::string("0"));
}
