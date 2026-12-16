# SoundMirror 빌드
#   make test              이 컴퓨터(Mac/Linux)에서 코어 테스트 (FILTER=이름일부 로 골라 실행)
#   make test-asan         주소·미정의 동작 검사기를 켜고 코어 테스트
#   make win               mingw-w64로 윈도우용 SoundMirror.exe, smtest.exe 교차 빌드
#   make win-tests         윈도우용 run_tests.exe 교차 빌드 (윈도우에서 실행)
#   make check-win-headers 윈도우 헤더만 문법 검사

HOST_CXX ?= c++
WIN_CXX  ?= x86_64-w64-mingw32-g++
WINDRES  ?= x86_64-w64-mingw32-windres
BUILD    ?= build

CXXSTD := -std=c++17
WARN   := -Wall -Wextra -Wpedantic -Werror

CORE_SRC   := $(wildcard src/core/*.cpp)
WIN_SRC    := $(wildcard src/win/*.cpp)
APP_SRC    := $(wildcard src/app/*.cpp)
TEST_SRC   := $(wildcard tests/*.cpp)
SMTEST_SRC := $(wildcard tools/smtest/*.cpp)
CORE_HDR   := $(wildcard src/core/*.h)
WIN_HDR    := $(wildcard src/win/*.h)
APP_HDR    := $(wildcard src/app/*.h)
TEST_HDR   := $(wildcard tests/*.h)

HOST_FLAGS  := $(CXXSTD) $(WARN) -Isrc
WIN_DEFS    := -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00
WIN_FLAGS   := $(CXXSTD) -O2 $(WARN) -Wconversion $(WIN_DEFS) -municode -Isrc
WIN_LDFLAGS := -static -static-libgcc -static-libstdc++
WIN_LIBS    := -lole32 -luuid -lavrt -lcomctl32 -lshell32 -luser32 -lgdi32 -ladvapi32

.PHONY: all test test-asan win win-tests check-win-headers clean

all: test win

# ---- 이 컴퓨터에서 도는 코어 테스트 ----
$(BUILD)/host/run_tests: $(CORE_SRC) $(TEST_SRC) $(CORE_HDR) $(TEST_HDR)
	@mkdir -p $(dir $@)
	$(HOST_CXX) $(HOST_FLAGS) -O2 $(CORE_SRC) $(TEST_SRC) -o $@

test: $(BUILD)/host/run_tests
	./$(BUILD)/host/run_tests $(FILTER)

$(BUILD)/asan/run_tests: $(CORE_SRC) $(TEST_SRC) $(CORE_HDR) $(TEST_HDR)
	@mkdir -p $(dir $@)
	$(HOST_CXX) $(HOST_FLAGS) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined \
		$(CORE_SRC) $(TEST_SRC) -o $@

test-asan: $(BUILD)/asan/run_tests
	./$(BUILD)/asan/run_tests $(FILTER)

# ---- 윈도우용 교차 빌드 ----
$(BUILD)/win/app.res.o: src/app/app.rc src/app/resource.h src/app/version.h src/app/app.manifest src/app/icon.ico
	@mkdir -p $(dir $@)
	$(WINDRES) -I src/app -O coff src/app/app.rc -o $@

$(BUILD)/win/SoundMirror.exe: $(CORE_SRC) $(WIN_SRC) $(APP_SRC) $(CORE_HDR) $(WIN_HDR) $(APP_HDR) $(BUILD)/win/app.res.o
	@mkdir -p $(dir $@)
	$(WIN_CXX) $(WIN_FLAGS) -mwindows $(CORE_SRC) $(WIN_SRC) $(APP_SRC) $(BUILD)/win/app.res.o \
		-o $@ $(WIN_LDFLAGS) $(WIN_LIBS)

$(BUILD)/win/smtest.exe: $(CORE_SRC) $(WIN_SRC) $(SMTEST_SRC) $(CORE_HDR) $(WIN_HDR)
	@mkdir -p $(dir $@)
	$(WIN_CXX) $(WIN_FLAGS) $(CORE_SRC) $(WIN_SRC) $(SMTEST_SRC) -o $@ $(WIN_LDFLAGS) $(WIN_LIBS)

$(BUILD)/win/run_tests.exe: $(CORE_SRC) $(TEST_SRC) $(CORE_HDR) $(TEST_HDR)
	@mkdir -p $(dir $@)
	$(WIN_CXX) $(CXXSTD) -O2 $(WARN) -Wconversion -Isrc $(CORE_SRC) $(TEST_SRC) -o $@ $(WIN_LDFLAGS)

win: $(BUILD)/win/SoundMirror.exe $(BUILD)/win/smtest.exe

win-tests: $(BUILD)/win/run_tests.exe

check-win-headers:
	$(WIN_CXX) $(WIN_FLAGS) -fsyntax-only tools/check_win_headers.cpp

clean:
	rm -rf $(BUILD)
