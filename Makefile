# ==============================================================
# MemAnalyzer v2  —  Root Makefile
# Two instrumentation modes:
#   1. --wrap   (link-time)     →  make / make run
#   2. LD_PRELOAD (run-time)    →  make preload / make run-preload
# ==============================================================

CC       := gcc
CFLAGS   := -g3 -O0 -Wall -Wextra -Wno-unused-result -Iengine
LDFLAGS  := -rdynamic -lpthread -ldl
WRAPPED  := malloc free realloc calloc reallocarray strdup strndup \
            getline getdelim __getdelim
comma    := ,
empty    :=
space    := $(empty) $(empty)
WRAP     := -Wl,$(subst $(space),$(comma),$(addprefix --wrap=,$(WRAPPED)))

# gdb_integration.c is optional: it is built only if present.
ENGINE_WRAP_SRC    := engine/mem_engine.c engine/interceptor.c $(wildcard engine/gdb_integration.c)
ENGINE_PRELOAD_SRC := engine/mem_engine.c engine/preload.c
ENGINE_HDR         := engine/mem_engine.h
TARGET_SRC         := target/target_app.c
BUILD_DIR          := build

.PHONY: all run preload run-preload lib dashboard test check clean help

# ── Mode 1: --wrap (full engine, canaries, JSON) ─────────────
all: $(BUILD_DIR)/memanalyzer_target

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

# The demo target's bugs are intentional, so silence the matching warnings.
$(BUILD_DIR)/memanalyzer_target: $(TARGET_SRC) $(ENGINE_WRAP_SRC) $(ENGINE_HDR) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -DMA_ENGINE -Wno-use-after-free -Wno-unused-parameter -o $@ $(filter %.c,$^) $(WRAP) $(LDFLAGS)

run: $(BUILD_DIR)/memanalyzer_target
	cd $(BUILD_DIR) && ./memanalyzer_target
	cp $(BUILD_DIR)/memtrace.json dashboard/memtrace.json
	python3 scripts/embed_demo.py

# ── Mode 2: LD_PRELOAD (lightweight, no recompile needed) ────
preload: $(BUILD_DIR)/memanalyzer.so

$(BUILD_DIR)/memanalyzer.so: $(ENGINE_PRELOAD_SRC) $(ENGINE_HDR) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -shared -fPIC -o $@ $(filter %.c,$^) -lpthread -ldl

# An uninstrumented copy of the demo, to preload into.
$(BUILD_DIR)/target_plain: $(TARGET_SRC) | $(BUILD_DIR)
	$(CC) -g -O0 -o $@ $^

run-preload: $(BUILD_DIR)/target_plain $(BUILD_DIR)/memanalyzer.so
	LD_PRELOAD=$(CURDIR)/$(BUILD_DIR)/memanalyzer.so $(BUILD_DIR)/target_plain

# ── Library for profiling your own program ───────────────────
lib: $(BUILD_DIR)/libmemanalyzer.a $(BUILD_DIR)/wrap.flags

$(BUILD_DIR)/libmemanalyzer.a: $(ENGINE_WRAP_SRC) $(ENGINE_HDR) | $(BUILD_DIR)
	rm -f $@ $(BUILD_DIR)/*.o
	cd $(BUILD_DIR) && $(CC) $(CFLAGS:-Iengine=-I../engine) -c $(addprefix ../,$(filter %.c,$^))
	ar rcs $@ $(BUILD_DIR)/*.o

$(BUILD_DIR)/wrap.flags: Makefile | $(BUILD_DIR)
	echo '$(WRAP)' > $@

# ── Dashboard (needs Node; the built page is committed) ──────
dashboard:
	cd dashboard/app && npm ci && npm test && npm run build
	cp dashboard/app/dist/index.html dashboard/memanalyzer_v2.html
	python3 scripts/embed_demo.py

# ── Tests / Analysis / Clean / Help ──────────────────────────
$(BUILD_DIR)/test_canary: tests/test_canary.c $(ENGINE_WRAP_SRC) $(ENGINE_HDR) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(filter %.c,$^) $(WRAP) $(LDFLAGS)

$(BUILD_DIR)/test_%: tests/test_%.c $(BUILD_DIR)/libmemanalyzer.a $(BUILD_DIR)/wrap.flags
	$(CC) -g -O2 -fno-builtin -Wall -Wno-unused-result -o $@ $< \
	  $(BUILD_DIR)/libmemanalyzer.a $(WRAP) $(LDFLAGS)

test: $(BUILD_DIR)/test_libc $(BUILD_DIR)/test_crash $(BUILD_DIR)/memanalyzer_target $(BUILD_DIR)/test_canary $(BUILD_DIR)/target_plain $(BUILD_DIR)/memanalyzer.so
	@bash scripts/run_tests.sh

check:
	cppcheck --enable=warning,portability --error-exitcode=1 --inline-suppr \
	  --suppress=missingIncludeSystem -Iengine engine

clean:
	rm -rf $(BUILD_DIR)

help:
	@printf "\n  make              --wrap build (canaries + JSON)\n"
	@printf "  make run          Run demo + copy trace to dashboard/\n"
	@printf "  make preload      Build LD_PRELOAD .so\n"
	@printf "  make run-preload  Run demo under LD_PRELOAD\n"
	@printf "  make lib          Build the library for your own program\n"
	@printf "  make dashboard    Rebuild the React dashboard\n"
	@printf "  make test         Run test suite\n"
	@printf "  make check        cppcheck static analysis\n"
	@printf "  make clean        Remove build/\n\n"
