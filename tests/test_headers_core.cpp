// 코어 헤더가 모두 함께 컴파일되는지 확인
#include "core/audio_format.h"
#include "core/channel_map.h"
#include "core/device_match.h"
#include "core/drift_controller.h"
#include "core/ini_file.h"
#include "core/latency.h"
#include "core/mirror_pipeline.h"
#include "core/resampler.h"
#include "core/route.h"
#include "core/text_util.h"
#include "test_framework.h"

SM_TEST(headers_compile) { CHECK(true); }
