# ==============================================================
# MemAnalyzer v2  —  Root Makefile
# Two instrumentation modes:
#   1. --wrap   (compile-time)  →  make / make run
#   2. LD_PRELOAD (run-time)    →  make preload / make run-preload
# ==============================================================

CC       := gcc
CFLAGS   := -g3 -O0 -Wall -Wextra -Wno-unused-result -Iengine
LDFLAGS  := -lpthread -rdynamic
WRAP     := -Wl,--wrap=malloc,--wrap=free,--wrap=realloc,--wrap=calloc

ENGINE_WRAP_SRC    := engine/mem_engine.c engine/interceptor.c engine/gdb_integration.c
ENGINE_PRELOAD_SRC := engine/mem_engine.c engine/preload.c
TARGET_SRC         := target/target_app.c
BUILD_DIR          := build

.PHONY: all run preload run-preload clean test engine.so help

# ── Mode 1: --wrap (full engine, canaries, JSON) ─────────────
all: $(BUILD_DIR)/memanalyzer_target

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/memanalyzer_target: $(TARGET_SRC) $(ENGINE_WRAP_SRC) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $^ $(WRAP) $(LDFLAGS)
	@printf "\n  \033[32m✓\033[0m  --wrap build → $(BUILD_DIR)/memanalyzer_target\n\n"

run: $(BUILD_DIR)/memanalyzer_target
	cd $(BUILD_DIR) && ./memanalyzer_target
	@cp $(BUILD_DIR)/memtrace.json dashboard/memtrace.json 2>/dev/null && \
	  printf "\n  \033[32m✓\033[0m  Trace → dashboard/memtrace.json\n" || true

# ── Mode 2: LD_PRELOAD (lightweight, no recompile needed) ────
preload: $(BUILD_DIR)/memanalyzer.so

$(BUILD_DIR)/memanalyzer.so: $(ENGINE_PRELOAD_SRC) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -shared -fPIC -o $@ $^ -lpthread -ldl -rdynamic
	@printf "\n  \033[32m✓\033[0m  LD_PRELOAD shim → $(BUILD_DIR)/memanalyzer.so\n\n"

run-preload: $(BUILD_DIR)/memanalyzer_target $(BUILD_DIR)/memanalyzer.so
	LD_PRELOAD=$(BUILD_DIR)/memanalyzer.so $(BUILD_DIR)/memanalyzer_target

# ── Shared engine library ────────────────────────────────────
engine.so: $(ENGINE_WRAP_SRC) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -shared -fPIC -o $(BUILD_DIR)/engine.so $^ -lpthread

# ── Tests / Clean / Help ─────────────────────────────────────
test: $(BUILD_DIR)/memanalyzer_target
	@bash scripts/run_tests.sh

clean:
	rm -rf $(BUILD_DIR)

help:
	@printf "\n  make              --wrap build (canaries + JSON)\n"
	@printf "  make run          Run + copy trace to dashboard/\n"
	@printf "  make preload      Build LD_PRELOAD .so\n"
	@printf "  make run-preload  Run target under LD_PRELOAD\n"
	@printf "  make test         Run test suite\n"
	@printf "  make clean        Remove build/\n\n"
