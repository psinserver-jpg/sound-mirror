// 캡처 지연(lag) 안전장치와 세션별 리샘플러 탭 수 테스트
#include <limits>

#include "core/lag_guard.h"
#include "test_framework.h"

namespace {

sm::LagGuard makeGuard(double srcRate, double bufferMs, int taps) {
    sm::LagGuardConfig c;
    c.srcRate = srcRate;
    c.bufferMs = bufferMs;
    c.resamplerTaps = taps;
    sm::LagGuard g;
    g.configure(c);
    return g;
}

}  // namespace

SM_TEST(lag_guard_limits_follow_buffer_budget) {
    // 48k, 보통(20ms), 64탭: 상한 = (20 - 32/48 - 2) ms = 17.333 ms = 832 프레임, 하한 = -5 ms = -240 프레임
    const sm::LagGuard normal = makeGuard(48000.0, 20.0, 64);
    CHECK_NEAR(normal.maxFrames(), 832.0, 1e-9);
    CHECK_NEAR(normal.minFrames(), -240.0, 1e-9);
    CHECK(normal.enabled());
    CHECK(normal.offReason() == sm::LagOffReason::None);

    // 8k 모노, 짧게(15ms), 64탭: lookahead 4 ms라 상한 = 9 ms = 72 프레임
    const sm::LagGuard narrow = makeGuard(8000.0, 15.0, 64);
    CHECK_NEAR(narrow.maxFrames(), 72.0, 1e-9);
    CHECK_NEAR(narrow.minFrames(), -40.0, 1e-9);

    // 192k, 256탭: lookahead는 시간으로 0.667 ms 그대로
    const sm::LagGuard high = makeGuard(192000.0, 20.0, 256);
    CHECK_NEAR(high.maxFrames(), (20.0 - 128.0 * 1000.0 / 192000.0 - 2.0) * 192.0, 1e-6);

    // 버퍼 예산이 lookahead + 여유보다 작으면 상한은 0 (양수 lag는 모두 끈다)
    const sm::LagGuard tiny = makeGuard(48000.0, 2.0, 64);
    CHECK_NEAR(tiny.maxFrames(), 0.0, 1e-12);
}

SM_TEST(lag_guard_accepts_in_range_and_clamps_negative) {
    sm::LagGuard g = makeGuard(48000.0, 20.0, 64);
    CHECK_NEAR(g.accept(480.0, 1.0), 480.0, 1e-12);
    CHECK_NEAR(g.accept(832.0, 1.1), 832.0, 1e-12);  // 상한 그대로는 받는다
    CHECK_NEAR(g.accept(-100.0, 1.2), 0.0, 1e-12);   // -5ms 안의 음수는 0으로 자르고 켠 채 둔다
    CHECK_NEAR(g.accept(-240.0, 1.3), 0.0, 1e-12);
    CHECK(g.enabled());
    CHECK(g.offReason() == sm::LagOffReason::None);
}

SM_TEST(lag_guard_out_of_range_disables_for_session) {
    sm::LagGuard high = makeGuard(48000.0, 20.0, 64);
    CHECK_NEAR(high.accept(900.0, 3.5), 0.0, 1e-12);  // 17.33 ms 넘음 -> 끈다
    CHECK(!high.enabled());
    CHECK(high.offReason() == sm::LagOffReason::OutOfRange);
    CHECK_NEAR(high.offValueFrames(), 900.0, 1e-12);
    CHECK_NEAR(high.offAtSec(), 3.5, 1e-12);
    CHECK_NEAR(high.accept(100.0, 4.0), 0.0, 1e-12);  // 한번 끄면 그 세션 내내 0
    CHECK(high.offReason() == sm::LagOffReason::OutOfRange);
    CHECK_NEAR(high.offAtSec(), 3.5, 1e-12);

    sm::LagGuard low = makeGuard(48000.0, 20.0, 64);
    CHECK_NEAR(low.accept(-241.0, 2.0), 0.0, 1e-12);
    CHECK(!low.enabled());
    CHECK(low.offReason() == sm::LagOffReason::OutOfRange);

    sm::LagGuard nan = makeGuard(48000.0, 20.0, 64);
    CHECK_NEAR(nan.accept(std::numeric_limits<double>::quiet_NaN(), 2.0), 0.0, 1e-12);
    CHECK(!nan.enabled());
    CHECK(nan.offReason() == sm::LagOffReason::OutOfRange);
}

SM_TEST(lag_guard_timestamp_error_disables) {
    sm::LagGuard g = makeGuard(48000.0, 20.0, 64);
    g.disableForTimestampError(7.0);
    CHECK(!g.enabled());
    CHECK(g.offReason() == sm::LagOffReason::TimestampError);
    CHECK_NEAR(g.offAtSec(), 7.0, 1e-12);
    CHECK_NEAR(g.accept(100.0, 8.0), 0.0, 1e-12);
    // 이미 꺼진 뒤의 다른 이유는 첫 이유를 바꾸지 않는다
    g.noteUnderruns(0, 8.0);
    g.noteUnderruns(5, 9.0);
    CHECK(g.offReason() == sm::LagOffReason::TimestampError);
}

SM_TEST(lag_guard_repeated_underruns_disable) {
    sm::LagGuard g = makeGuard(48000.0, 20.0, 64);
    CHECK_NEAR(g.accept(300.0, 0.5), 300.0, 1e-12);
    g.noteUnderruns(4, 0.5);  // 첫 값은 기준일 뿐 (세션 전 누계가 남아 있어도 세지 않는다)
    CHECK(g.enabled());
    g.noteUnderruns(5, 1.0);  // 첫 증가
    CHECK(g.enabled());
    g.noteUnderruns(5, 5.0);  // 그대로
    CHECK(g.enabled());
    CHECK_NEAR(g.accept(310.0, 5.5), 310.0, 1e-12);
    g.noteUnderruns(6, 6.0);  // 10초 안에 두 번째 증가 -> 끈다
    CHECK(!g.enabled());
    CHECK(g.offReason() == sm::LagOffReason::Underruns);
    CHECK_NEAR(g.offAtSec(), 6.0, 1e-12);
    CHECK_NEAR(g.offValueFrames(), 310.0, 1e-12);  // 끈 순간 쓰던 lag
    CHECK_NEAR(g.accept(300.0, 6.1), 0.0, 1e-12);

    // 10초보다 멀리 떨어진 두 번은 끄지 않는다
    sm::LagGuard sparse = makeGuard(48000.0, 20.0, 64);
    sparse.noteUnderruns(0, 0.0);
    sparse.noteUnderruns(1, 1.0);
    sparse.noteUnderruns(2, 11.5);
    CHECK(sparse.enabled());
    sparse.noteUnderruns(3, 20.0);  // 앞 증가(11.5초)와 8.5초 차이 -> 끈다
    CHECK(!sparse.enabled());

    // 한 번에 2 이상 늘면 바로 끈다
    sm::LagGuard jump = makeGuard(48000.0, 20.0, 64);
    jump.noteUnderruns(0, 0.0);
    jump.noteUnderruns(2, 1.0);
    CHECK(!jump.enabled());
    CHECK(jump.offReason() == sm::LagOffReason::Underruns);
}

SM_TEST(lag_guard_configure_resets_state) {
    sm::LagGuard g = makeGuard(48000.0, 20.0, 64);
    g.accept(5000.0, 1.0);
    CHECK(!g.enabled());
    sm::LagGuardConfig c;
    c.srcRate = 44100.0;
    c.bufferMs = 40.0;
    c.resamplerTaps = 64;
    g.configure(c);
    CHECK(g.enabled());
    CHECK(g.offReason() == sm::LagOffReason::None);
    CHECK_NEAR(g.offAtSec(), 0.0, 1e-12);
    CHECK_NEAR(g.offValueFrames(), 0.0, 1e-12);
    CHECK_NEAR(g.maxFrames(), (40.0 - 32.0 * 1000.0 / 44100.0 - 2.0) * 44.1, 1e-6);
    // 기준값도 새로 잡는다
    g.noteUnderruns(10, 0.0);
    g.noteUnderruns(11, 1.0);
    CHECK(g.enabled());
}

SM_TEST(lag_guard_invalid_config_is_safe) {
    // 표본율이 이상하면 48k로 본다, 탭 음수는 0, 버퍼 NaN은 0 (상한 0)
    sm::LagGuardConfig c;
    c.srcRate = 0.0;
    c.bufferMs = std::numeric_limits<double>::quiet_NaN();
    c.resamplerTaps = -4;
    sm::LagGuard g;
    g.configure(c);
    CHECK_NEAR(g.maxFrames(), 0.0, 1e-12);
    CHECK_NEAR(g.minFrames(), -240.0, 1e-9);
    CHECK_NEAR(g.accept(0.0, 0.0), 0.0, 1e-12);
    CHECK(g.enabled());
    CHECK_NEAR(g.accept(1.0, 0.1), 0.0, 1e-12);
    CHECK(!g.enabled());
}

SM_TEST(resampler_taps_scale_with_decimation) {
    CHECK_EQ(sm::resamplerTapsFor(48000.0, 48000.0), 64);
    CHECK_EQ(sm::resamplerTapsFor(44100.0, 48000.0), 64);
    CHECK_EQ(sm::resamplerTapsFor(48000.0, 44100.0), 64);   // 8.8% 내림은 64로 충분
    CHECK_EQ(sm::resamplerTapsFor(8000.0, 48000.0), 64);
    CHECK_EQ(sm::resamplerTapsFor(88200.0, 48000.0), 128);
    CHECK_EQ(sm::resamplerTapsFor(96000.0, 48000.0), 128);
    CHECK_EQ(sm::resamplerTapsFor(96000.0, 44100.0), 192);
    CHECK_EQ(sm::resamplerTapsFor(192000.0, 48000.0), 256);
    CHECK_EQ(sm::resamplerTapsFor(384000.0, 48000.0), 256);  // 상한 256
    CHECK_EQ(sm::resamplerTapsFor(0.0, 48000.0), 64);
    CHECK_EQ(sm::resamplerTapsFor(48000.0, std::numeric_limits<double>::quiet_NaN()), 64);
}
