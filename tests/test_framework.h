#pragma once
// 외부 의존성 없는 아주 작은 테스트 러너.
// 사용법: SM_TEST(이름) { CHECK(...); CHECK_EQ(a, b); CHECK_NEAR(a, b, 허용오차); }
// 실패해도 그 테스트의 나머지 검사는 계속 진행하고, 결과는 끝에 모아서 알려 준다.
#include <cmath>
#include <cstdio>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace sm_test {

using TestFn = void (*)();

struct TestCase {
    const char* name;
    TestFn fn;
};

std::vector<TestCase>& registry();

struct Registrar {
    Registrar(const char* name, TestFn fn) { registry().push_back({name, fn}); }
};

void reportFailure(const char* file, int line, const std::string& message);

// 값 출력용. 문자열·열거형·정수를 읽기 좋은 문자열로 바꾼다.
std::string show(const std::string& v);
std::string show(const std::wstring& v);
std::string show(const char* v);
std::string show(const wchar_t* v);
inline std::string show(bool v) { return v ? "true" : "false"; }

template <class T>
std::string show(const T& v) {
    if constexpr (std::is_enum<T>::value) {
        return std::to_string(static_cast<long long>(v));
    } else if constexpr (std::is_integral<T>::value) {
        return std::to_string(v);
    } else {
        std::ostringstream os;
        os.precision(10);
        os << v;
        return os.str();
    }
}

}  // namespace sm_test

#define SM_TEST(name)                                                                   \
    static void sm_test_fn_##name();                                                    \
    static ::sm_test::Registrar sm_test_reg_##name(#name, &sm_test_fn_##name);          \
    static void sm_test_fn_##name()

#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) ::sm_test::reportFailure(__FILE__, __LINE__, "CHECK(" #cond ")");  \
    } while (0)

#define CHECK_EQ(a, b)                                                                  \
    do {                                                                                \
        const auto& sm_a_ = (a);                                                        \
        const auto& sm_b_ = (b);                                                        \
        if (!(sm_a_ == sm_b_)) {                                                        \
            std::ostringstream sm_os_;                                                  \
            sm_os_ << "CHECK_EQ(" #a ", " #b ") : " << ::sm_test::show(sm_a_)           \
                   << " != " << ::sm_test::show(sm_b_);                                 \
            ::sm_test::reportFailure(__FILE__, __LINE__, sm_os_.str());                 \
        }                                                                               \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                           \
    do {                                                                                \
        const double sm_a_ = static_cast<double>(a);                                    \
        const double sm_b_ = static_cast<double>(b);                                    \
        const double sm_t_ = static_cast<double>(tol);                                  \
        if (!(std::fabs(sm_a_ - sm_b_) <= sm_t_)) {                                     \
            std::ostringstream sm_os_;                                                  \
            sm_os_.precision(12);                                                       \
            sm_os_ << "CHECK_NEAR(" #a ", " #b ", " #tol ") : " << sm_a_ << " vs "      \
                   << sm_b_ << " (diff " << std::fabs(sm_a_ - sm_b_) << ")";            \
            ::sm_test::reportFailure(__FILE__, __LINE__, sm_os_.str());                 \
        }                                                                               \
    } while (0)
