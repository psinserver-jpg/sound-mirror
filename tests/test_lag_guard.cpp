// 캡처 지연(lag) 안전장치와 세션별 리샘플러 탭 수 테스트
#include <limits>

#include "core/lag_guard.h"
#include "test_framework.h"

namespace {

sm::LagGuard makeGuard(double srcRate, double bufferMs) {
    sm::LagGuardConfig c;
    c.srcRate = srcRate;
    c.bufferMs = bufferMs;
    sm::LagGuard g;
    g.configure(c);
    return g;
}

// 처음 측정 기간을 지나 lag를 쓰는 상태로 만든다: 0초에 측정을 시작하고 kProbationSec초에 적용을 시작한다
void passProbation(sm::LagGuard& g) {
    g.accept(0.0, 0.0);
    g.accept(0.0, sm::LagGuard::kProbationSec);
}

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

}  // namespace

SM_TEST(lag_guard_limits_follow_buffer_budget) {
    // 상한 = max(0, 설정 목표 - 2ms), 하한 = -5ms. 파이프라인 목표 채움에는 리샘플러 lookahead가 따로 더해지므로
    // lag가 상한이어도 버퍼에는 lookahead + 2ms가 남는다 (상한에서 lookahead를 빼지 않는다).
    // 48k, 보통(20ms): 상한 18ms = 864 프레임, 하한 -240 프레임
    const sm::LagGuard normal = makeGuard(48000.0, 20.0);
    CHECK_NEAR(normal.maxFrames(), 864.0, 1e-9);
    CHECK_NEAR(normal.minFrames(), -240.0, 1e-9);
    CHECK(normal.enabled());
    CHECK(!normal.applied());
    CHECK(normal.offReason() == sm::LagOffReason::None);

    // 8k 모노, 짧게(15ms): 상한 13ms = 104 프레임 (lookahead 4ms는 파이프라인 목표에 들어 있다)
    const sm::LagGuard narrow = makeGuard(8000.0, 15.0);
    CHECK_NEAR(narrow.maxFrames(), 104.0, 1e-9);
    CHECK_NEAR(narrow.minFrames(), -40.0, 1e-9);

    // 192k, 보통(20ms): 표본율만 바뀐다 (18ms = 3456 프레임)
    const sm::LagGuard high = makeGuard(192000.0, 20.0);
    CHECK_NEAR(high.maxFrames(), 3456.0, 1e-6);

    // 설정 목표가 여유 2ms 이하면 상한은 0 (양수 lag는 모두 끈다)
    const sm::LagGuard tiny = makeGuard(48000.0, 2.0);
    CHECK_NEAR(tiny.maxFrames(), 0.0, 1e-12);
    const sm::LagGuard tinier = makeGuard(48000.0, 1.0);
    CHECK_NEAR(tinier.maxFrames(), 0.0, 1e-12);
}

SM_TEST(lag_guard_accepts_in_range_and_clamps_negative) {
    sm::LagGuard g = makeGuard(48000.0, 20.0);
    passProbation(g);
    CHECK(g.applied());
    CHECK_NEAR(g.accept(480.0, 1.5), 480.0, 1e-12);
    CHECK_NEAR(g.accept(864.0, 1.6), 864.0, 1e-12);  // 상한 그대로는 받는다
    CHECK_NEAR(g.accept(-100.0, 1.7), 0.0, 1e-12);   // -5ms 안의 음수는 0으로 자르고 켠 채 둔다
    CHECK_NEAR(g.accept(-240.0, 1.8), 0.0, 1e-12);
    CHECK(g.enabled());
    CHECK(g.offReason() == sm::LagOffReason::None);
}

SM_TEST(lag_guard_out_of_range_disables_for_session) {
    sm::LagGuard high = makeGuard(48000.0, 20.0);
    passProbation(high);
    CHECK_NEAR(high.accept(865.0, 3.5), 0.0, 1e-12);  // 18 ms 넘음 -> 끈다
    CHECK(!high.enabled());
    CHECK(high.offReason() == sm::LagOffReason::OutOfRange);
    CHECK_NEAR(high.offValueFrames(), 865.0, 1e-12);
    CHECK_NEAR(high.offAtSec(), 3.5, 1e-12);
    CHECK_NEAR(high.accept(100.0, 4.0), 0.0, 1e-12);  // 한번 끄면 그 세션 내내 0
    CHECK(high.offReason() == sm::LagOffReason::OutOfRange);
    CHECK_NEAR(high.offAtSec(), 3.5, 1e-12);
    CHECK(high.applied());  // 쓰다가 껐다

    sm::LagGuard low = makeGuard(48000.0, 20.0);
    passProbation(low);
    CHECK_NEAR(low.accept(-241.0, 2.0), 0.0, 1e-12);
    CHECK(!low.enabled());
    CHECK(low.offReason() == sm::LagOffReason::OutOfRange);

    sm::LagGuard nan = makeGuard(48000.0, 20.0);
    passProbation(nan);
    CHECK_NEAR(nan.accept(kNaN, 2.0), 0.0, 1e-12);
    CHECK(!nan.enabled());
    CHECK(nan.offReason() == sm::LagOffReason::OutOfRange);
}

SM_TEST(lag_guard_probation_returns_zero_for_first_second) {
    // 처음 측정 기간: 첫 accept부터 1초 동안은 범위 안 값이어도 0을 돌려준다. 그 뒤로는 max(0, raw).
    // (세션을 시작하자마자 lag를 쓰면 흐름이 버퍼를 lag만큼 덜 쌓은 채 시작하고, 곧바로 lag를 끄면 그만큼 모자란다)
    CHECK_NEAR(sm::LagGuard::kProbationSec, 1.0, 1e-12);
    sm::LagGuard g = makeGuard(48000.0, 20.0);
    CHECK(!g.applied());
    CHECK_NEAR(g.accept(480.0, 0.25), 0.0, 1e-12);  // 측정 시작 (첫 accept 시각 0.25초)
    CHECK_NEAR(g.accept(864.0, 0.75), 0.0, 1e-12);  // 상한 안이면 끄지 않고 0
    CHECK_NEAR(g.accept(500.0, 1.2), 0.0, 1e-12);   // 0.95초 지남: 아직 0
    CHECK(g.enabled());
    CHECK(!g.applied());
    CHECK_NEAR(g.accept(510.0, 1.25), 510.0, 1e-12);  // 1초 지남: 이제 쓴다
    CHECK(g.applied());
    CHECK_NEAR(g.accept(-100.0, 1.3), 0.0, 1e-12);  // 적용한 뒤에는 지금 규칙 그대로 (음수는 0)
    CHECK_NEAR(g.accept(470.0, 1.4), 470.0, 1e-12);
    CHECK(g.enabled());
    CHECK(g.offReason() == sm::LagOffReason::None);

    // 시각이 NaN이면 측정 기간이 끝났다고 보지 않는다 (lag 0 쪽이 안전하다)
    sm::LagGuard t = makeGuard(48000.0, 20.0);
    CHECK_NEAR(t.accept(480.0, 0.0), 0.0, 1e-12);
    CHECK_NEAR(t.accept(480.0, kNaN), 0.0, 1e-12);
    CHECK(t.enabled());
    CHECK(!t.applied());
    CHECK_NEAR(t.accept(480.0, 1.0), 480.0, 1e-12);
    CHECK(t.applied());
}

SM_TEST(lag_guard_probation_still_checks_range) {
    // 측정 기간에도 범위 검사가 먼저다: 범위 밖이나 NaN이면 OutOfRange로 끄고, 그 세션은 기간이 지나도 0
    sm::LagGuard g = makeGuard(48000.0, 20.0);
    CHECK_NEAR(g.accept(480.0, 0.0), 0.0, 1e-12);
    CHECK_NEAR(g.accept(865.0, 0.5), 0.0, 1e-12);
    CHECK(!g.enabled());
    CHECK(g.offReason() == sm::LagOffReason::OutOfRange);
    CHECK_NEAR(g.offValueFrames(), 865.0, 1e-12);
    CHECK_NEAR(g.offAtSec(), 0.5, 1e-12);
    CHECK_NEAR(g.accept(480.0, 2.0), 0.0, 1e-12);
    CHECK(!g.applied());  // 한 번도 쓰지 않았다

    sm::LagGuard first = makeGuard(48000.0, 20.0);  // 첫 값부터 범위 밖 (-5ms 아래)
    CHECK_NEAR(first.accept(-241.0, 0.0), 0.0, 1e-12);
    CHECK(!first.enabled());
    CHECK(first.offReason() == sm::LagOffReason::OutOfRange);

    sm::LagGuard nan = makeGuard(48000.0, 20.0);
    CHECK_NEAR(nan.accept(kNaN, 0.1), 0.0, 1e-12);
    CHECK(!nan.enabled());
    CHECK(nan.offReason() == sm::LagOffReason::OutOfRange);
}

SM_TEST(lag_guard_timestamp_error_disables) {
    sm::LagGuard g = makeGuard(48000.0, 20.0);
    g.disableForTimestampError(7.0);
    CHECK(!g.enabled());
    CHECK(g.offReason() == sm::LagOffReason::TimestampError);
    CHECK_NEAR(g.offAtSec(), 7.0, 1e-12);
    CHECK_NEAR(g.accept(100.0, 8.0), 0.0, 1e-12);
    // 이미 꺼진 뒤의 다른 이유는 첫 이유를 바꾸지 않는다
    g.noteUnderruns(0, 8.0);
    g.noteUnderruns(5, 9.0);
    CHECK(g.offReason() == sm::LagOffReason::TimestampError);
    CHECK(!g.applied());
}

SM_TEST(lag_guard_repeated_underruns_disable) {
    sm::LagGuard g = makeGuard(48000.0, 20.0);
    passProbation(g);
    CHECK_NEAR(g.accept(300.0, 1.5), 300.0, 1e-12);
    g.noteUnderruns(4, 1.5);  // 첫 값은 기준일 뿐 (세션 전 누계가 남아 있어도 세지 않는다)
    CHECK(g.enabled());
    g.noteUnderruns(5, 2.0);  // 첫 증가
    CHECK(g.enabled());
    g.noteUnderruns(5, 6.0);  // 그대로
    CHECK(g.enabled());
    CHECK_NEAR(g.accept(310.0, 6.5), 310.0, 1e-12);
    g.noteUnderruns(6, 7.0);  // 10초 안에 두 번째 증가 -> 끈다
    CHECK(!g.enabled());
    CHECK(g.offReason() == sm::LagOffReason::Underruns);
    CHECK_NEAR(g.offAtSec(), 7.0, 1e-12);
    CHECK_NEAR(g.offValueFrames(), 310.0, 1e-12);  // 끈 순간 쓰던 lag
    CHECK_NEAR(g.accept(300.0, 7.1), 0.0, 1e-12);

    // 10초보다 멀리 떨어진 두 번은 끄지 않는다
    sm::LagGuard sparse = makeGuard(48000.0, 20.0);
    passProbation(sparse);
    sparse.noteUnderruns(0, 1.0);
    sparse.noteUnderruns(1, 2.0);
    sparse.noteUnderruns(2, 12.5);
    CHECK(sparse.enabled());
    sparse.noteUnderruns(3, 21.0);  // 앞 증가(12.5초)와 8.5초 차이 -> 끈다
    CHECK(!sparse.enabled());

    // 한 번에 2 이상 늘면 바로 끈다
    sm::LagGuard jump = makeGuard(48000.0, 20.0);
    passProbation(jump);
    jump.noteUnderruns(0, 1.0);
    jump.noteUnderruns(2, 2.0);
    CHECK(!jump.enabled());
    CHECK(jump.offReason() == sm::LagOffReason::Underruns);
}

SM_TEST(lag_guard_underruns_count_only_while_applied) {
    // 측정 기간에는 lag를 쓰지 않으므로 그동안의 모자람은 lag 탓이 아니다: 기준값만 따라가고 세지 않는다.
    // 적용한 뒤에는 지금 규칙 그대로 (10초 안에 두 번이면 끈다)
    sm::LagGuard g = makeGuard(48000.0, 20.0);
    CHECK_NEAR(g.accept(300.0, 0.0), 0.0, 1e-12);
    g.noteUnderruns(0, 0.0);  // 기준값
    g.noteUnderruns(2, 0.3);  // 측정 기간에 한 번에 2: 세지 않는다
    g.noteUnderruns(3, 0.6);
    CHECK(g.enabled());
    CHECK_NEAR(g.accept(300.0, 1.0), 300.0, 1e-12);  // 적용 시작
    g.noteUnderruns(3, 1.0);  // 그대로 (기준값은 측정 기간에도 따라왔다)
    CHECK(g.enabled());
    g.noteUnderruns(4, 2.0);  // 적용 뒤 첫 증가 (측정 기간의 증가는 앞선 증가로 치지 않는다)
    CHECK(g.enabled());
    CHECK_NEAR(g.accept(320.0, 2.5), 320.0, 1e-12);
    g.noteUnderruns(5, 3.0);  // 10초 안에 두 번째 -> 끈다
    CHECK(!g.enabled());
    CHECK(g.offReason() == sm::LagOffReason::Underruns);
    CHECK_NEAR(g.offAtSec(), 3.0, 1e-12);
    CHECK_NEAR(g.offValueFrames(), 320.0, 1e-12);
    CHECK(g.applied());
}

SM_TEST(lag_guard_configure_resets_state) {
    sm::LagGuard g = makeGuard(48000.0, 20.0);
    passProbation(g);
    g.noteUnderruns(0, 1.0);
    g.noteUnderruns(1, 1.5);  // 이 세션의 첫 증가
    g.accept(5000.0, 2.0);
    CHECK(!g.enabled());
    sm::LagGuardConfig c;
    c.srcRate = 44100.0;
    c.bufferMs = 40.0;
    g.configure(c);
    CHECK(g.enabled());
    CHECK(!g.applied());
    CHECK(g.offReason() == sm::LagOffReason::None);
    CHECK_NEAR(g.offAtSec(), 0.0, 1e-12);
    CHECK_NEAR(g.offValueFrames(), 0.0, 1e-12);
    CHECK_NEAR(g.maxFrames(), (40.0 - 2.0) * 44.1, 1e-6);
    CHECK_NEAR(g.minFrames(), -5.0 * 44.1, 1e-9);
    // 기준값과 앞선 증가도 새로 잡는다: 새 세션의 첫 증가는 한 번째로 센다
    passProbation(g);
    g.noteUnderruns(10, 1.0);
    g.noteUnderruns(11, 2.0);
    CHECK(g.enabled());
}

SM_TEST(lag_guard_configure_restarts_probation) {
    // configure(새 세션)는 처음 측정 기간도 다시 시작한다
    sm::LagGuard g = makeGuard(48000.0, 20.0);
    passProbation(g);
    CHECK(g.applied());
    CHECK_NEAR(g.accept(480.0, 1.5), 480.0, 1e-12);
    sm::LagGuardConfig c;
    c.srcRate = 48000.0;
    c.bufferMs = 20.0;
    g.configure(c);
    CHECK(!g.applied());
    CHECK_NEAR(g.accept(480.0, 7.0), 0.0, 1e-12);  // 새 세션의 첫 accept부터 1초
    CHECK_NEAR(g.accept(480.0, 7.5), 0.0, 1e-12);
    CHECK(!g.applied());
    CHECK_NEAR(g.accept(480.0, 8.0), 480.0, 1e-12);
    CHECK(g.applied());
}

SM_TEST(lag_guard_invalid_config_is_safe) {
    // 표본율이 이상하면 48k로 본다, 버퍼 NaN은 0 (상한 0)
    sm::LagGuardConfig c;
    c.srcRate = 0.0;
    c.bufferMs = kNaN;
    sm::LagGuard g;
    g.configure(c);
    CHECK_NEAR(g.maxFrames(), 0.0, 1e-12);
    CHECK_NEAR(g.minFrames(), -240.0, 1e-9);
    CHECK_NEAR(g.accept(0.0, 0.0), 0.0, 1e-12);
    CHECK(g.enabled());
    CHECK_NEAR(g.accept(1.0, 0.1), 0.0, 1e-12);
    CHECK(!g.enabled());
    // 음수 버퍼, 무한대 버퍼, NaN 표본율도 상한 0, 하한 -240
    c.srcRate = kNaN;
    c.bufferMs = -10.0;
    g.configure(c);
    CHECK_NEAR(g.maxFrames(), 0.0, 1e-12);
    CHECK_NEAR(g.minFrames(), -240.0, 1e-9);
    c.bufferMs = std::numeric_limits<double>::infinity();
    g.configure(c);
    CHECK_NEAR(g.maxFrames(), 0.0, 1e-12);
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
