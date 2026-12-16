// 테스트 러너 본체. 사용법: run_tests [이름 일부]
// 출력은 CI 로그에서 깨지지 않게 ASCII로만 한다.
#include <chrono>
#include <cstdio>
#include <cstring>

#include "test_framework.h"

namespace sm_test {

std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

namespace {
bool g_currentFailed = false;
}

void reportFailure(const char* file, int line, const std::string& message) {
    g_currentFailed = true;
    std::fprintf(stderr, "    FAILED %s:%d: %s\n", file, line, message.c_str());
}

std::string show(const std::string& v) {
    std::string out = "\"";
    for (unsigned char c : v) {
        if (c >= 0x20 && c < 0x7F) {
            out += static_cast<char>(c);
        } else {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\x%02X", static_cast<unsigned>(c));
            out += buf;
        }
    }
    return out + "\"";
}

std::string show(const std::wstring& v) {
    std::string out = "L\"";
    for (wchar_t wc : v) {
        const unsigned long c = static_cast<unsigned long>(wc);
        if (c >= 0x20 && c < 0x7F) {
            out += static_cast<char>(c);
        } else {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "\\u%04lX", c);
            out += buf;
        }
    }
    return out + "\"";
}

std::string show(const char* v) { return show(std::string(v ? v : "")); }
std::string show(const wchar_t* v) { return show(std::wstring(v ? v : L"")); }

}  // namespace sm_test

int main(int argc, char** argv) {
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int passed = 0;
    int failed = 0;
    for (const auto& t : sm_test::registry()) {
        if (filter && std::strstr(t.name, filter) == nullptr) continue;
        sm_test::g_currentFailed = false;
        const auto start = std::chrono::steady_clock::now();
        t.fn();
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (sm_test::g_currentFailed) {
            ++failed;
            std::printf("[FAIL] %s (%.0f ms)\n", t.name, ms);
        } else {
            ++passed;
            std::printf("[PASS] %s (%.0f ms)\n", t.name, ms);
        }
        std::fflush(stdout);
    }
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed;
}
