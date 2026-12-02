# screen-ink — thin wrapper around CMake. All real build logic is in CMakeLists.txt.
#
#   make            configure (first time only) + build, in parallel
#   make run        build, then start with the drawing overlay showing
#   make install    build, then install the start/quit hotkey daemon (asks for the
#                   hotkey; or `make install HOTKEY=Ctrl+Alt+P`), runs at login
#   make uninstall  remove the hotkey daemon and its login entry
#   make test       build, then run the CTest suite in parallel
#   make rebuild    clean + build
#   make clean      delete the build directory
#
# Plain CMake + Ninja with whatever C/C++ compiler is on PATH (GCC or Clang;
# on Windows e.g. MinGW-w64 GCC). Ninja compiles everything in parallel and CMake
# writes build/compile_commands.json, which clangd picks up automatically.
#
# Overrides: make BUILD_TYPE=Debug   make JOBS=8   make CXX=clang++ CC=clang
# (changing the compiler needs `make rebuild`).

BUILD_DIR  ?= build
BUILD_TYPE ?= Release
GENERATOR  ?= Ninja

ifeq ($(OS),Windows_NT)
  EXE_EXT := .exe
  JOBS ?= $(NUMBER_OF_PROCESSORS)
else
  EXE_EXT :=
  JOBS ?= $(shell nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
endif
ifeq ($(strip $(JOBS)),)
  JOBS := 4
endif

CACHE := $(BUILD_DIR)/CMakeCache.txt
BIN   := $(BUILD_DIR)/screen-ink$(EXE_EXT)

# A build dir made with another generator can't be reused: CMake refuses to switch.
# Detect that from the cache and start fresh (build/ only holds generated files).
# $(file <) needs GNU Make 4+; macOS still ships 3.81, so fall back to grep there.
ifneq ($(wildcard $(CACHE)),)
  ifeq ($(firstword $(sort 4.0 $(MAKE_VERSION))),4.0)
    CACHE_TEXT := $(file < $(CACHE))
  else
    CACHE_TEXT := $(shell grep "^CMAKE_GENERATOR:INTERNAL=" $(CACHE))
  endif
  ifeq ($(findstring CMAKE_GENERATOR:INTERNAL=$(GENERATOR),$(CACHE_TEXT)),)
    $(info Build dir was made with a different generator; recreating it for $(GENERATOR).)
    $(shell cmake -E rm -rf $(BUILD_DIR))
  endif
endif

# Also lets CMake's own sub-builds (FetchContent) run in parallel.
export CMAKE_BUILD_PARALLEL_LEVEL := $(JOBS)

CONFIGURE := cmake -S . -B $(BUILD_DIR) -G "$(GENERATOR)" \
             -DCMAKE_BUILD_TYPE=$(BUILD_TYPE) -Wno-unused-cli

.PHONY: all configure build run install uninstall test rebuild clean help

all: build

# Configure only when there is no cache yet; after that `cmake --build`
# re-runs configuration by itself whenever CMakeLists.txt changes.
$(CACHE):
	$(CONFIGURE)

configure:
	$(CONFIGURE)

build: $(CACHE)
	cmake --build $(BUILD_DIR) --config $(BUILD_TYPE) --parallel $(JOBS)

run: build
	./$(BIN) --show

install: build
	./$(BIN) --install $(if $(HOTKEY),--hotkey "$(HOTKEY)")

uninstall:
	./$(BIN) --uninstall

test: build
	ctest --test-dir $(BUILD_DIR) -C $(BUILD_TYPE) --output-on-failure --parallel $(JOBS)

rebuild:
	$(MAKE) clean
	$(MAKE) build

clean:
	cmake -E rm -rf $(BUILD_DIR)

help:
	@echo "Targets: all (default), configure, build, run, install, uninstall, test, rebuild, clean"
	@echo "Variables: BUILD_DIR=$(BUILD_DIR) BUILD_TYPE=$(BUILD_TYPE) JOBS=$(JOBS) GENERATOR=$(GENERATOR)"
