# ==============================================================
# MemAnalyzer v2  —  Root Makefile
# The engine builds two ways:
#   1. linked in    →  make / make run     (build/memanalyzer.o)
#   2. preloaded    →  make run-preload    (build/libmemanalyzer.so)
# ==============================================================

CC       := gcc
CFLAGS   := -g3 -O0 -Wall -Wextra -Wno-unused-result -Iengine
# -fno-builtin: GCC must not rewrite calls inside the allocator itself.
ENGINE_CFLAGS := $(CFLAGS) -O2 -fPIC -fno-builtin -ftls-model=initial-exec
LDFLAGS  := -rdynamic -lpthread -ldl

ENGINE_SRC := engine/mem_engine.c engine/interpose.c
ENGINE_HDR := engine/mem_engine.h
TARGET_SRC := target/target_app.c
BUILD_DIR  := build

# The demo's bugs are intentional, so silence the matching warnings.
DEMO_FLAGS := -DMA_ENGINE -Wno-use-after-free -Wno-unused-parameter

.PHONY: all run preload run-preload lib kernel kernel-run kernel-test dashboard site test check clean help

all: $(BUILD_DIR)/memanalyzer_target

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

# ── The engine: one object to link, one library to preload ───
lib: $(BUILD_DIR)/memanalyzer.o $(BUILD_DIR)/libmemanalyzer.so
preload: $(BUILD_DIR)/libmemanalyzer.so

$(BUILD_DIR)/memanalyzer.o: $(ENGINE_SRC) $(ENGINE_HDR) | $(BUILD_DIR)
	$(CC) $(ENGINE_CFLAGS) -r -nostdlib -o $@ $(filter %.c,$^)

$(BUILD_DIR)/libmemanalyzer.so: $(ENGINE_SRC) $(ENGINE_HDR) | $(BUILD_DIR)
	$(CC) $(ENGINE_CFLAGS) -DMA_PRELOAD -shared -o $@ $(filter %.c,$^) -lpthread -ldl

# ── Demo ─────────────────────────────────────────────────────
$(BUILD_DIR)/memanalyzer_target: $(TARGET_SRC) $(BUILD_DIR)/memanalyzer.o
	$(CC) $(CFLAGS) $(DEMO_FLAGS) -o $@ $^ $(LDFLAGS)

run: $(BUILD_DIR)/memanalyzer_target
	cd $(BUILD_DIR) && ./memanalyzer_target
	cp $(BUILD_DIR)/memtrace.json dashboard/memtrace.json
	python3 scripts/embed_demo.py

# The same demo, built without the engine and preloaded into it.
$(BUILD_DIR)/target_plain: $(TARGET_SRC) | $(BUILD_DIR)
	$(CC) -g -O0 -rdynamic $(DEMO_FLAGS) -o $@ $^

run-preload: $(BUILD_DIR)/target_plain $(BUILD_DIR)/libmemanalyzer.so
	cd $(BUILD_DIR) && LD_PRELOAD=$(CURDIR)/$(BUILD_DIR)/libmemanalyzer.so ./target_plain

# ── Bare-metal kernel (needs qemu-system-x86) ────────────────
KERNEL_SRC    := kernel/boot.S kernel/serial.c kernel/mm.c kernel/main.c
KERNEL_CFLAGS := -g -O1 -Wall -Wextra -m64 -ffreestanding -fno-builtin -fno-pic \
                 -fno-pie -no-pie -mno-red-zone -mgeneral-regs-only \
                 -fno-stack-protector -fno-asynchronous-unwind-tables \
                 -fcf-protection=none -nostdlib -static

# Built as ELF64; Multiboot loaders want an ELF32 wrapper around it.
$(BUILD_DIR)/kernel64.elf: $(KERNEL_SRC) kernel/kernel.h kernel/linker.ld | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -T kernel/linker.ld -Wl,--build-id=none \
	  -Wl,-z,max-page-size=0x1000 -o $@ $(KERNEL_SRC)

$(BUILD_DIR)/kernel.elf: $(BUILD_DIR)/kernel64.elf
	objcopy -O elf32-i386 $< $@

kernel: $(BUILD_DIR)/kernel.elf

kernel-run: $(BUILD_DIR)/kernel.elf
	python3 scripts/run_kernel.py $< $(BUILD_DIR)/kernel64.elf $(BUILD_DIR)/kernel-trace.json

kernel-test: kernel-run
	python3 scripts/check_kernel.py $(BUILD_DIR)/kernel-trace.json

# ── Web site: the dashboard with fresh userspace and kernel traces ──
SITE := $(BUILD_DIR)/site

site: run kernel-test
	mkdir -p $(SITE)
	cp dashboard/memanalyzer_v2.html $(SITE)/index.html
	cp dashboard/memanalyzer_v2.html $(SITE)/kernel.html
	python3 scripts/embed_demo.py $(BUILD_DIR)/memtrace.json $(SITE)/index.html
	python3 scripts/embed_demo.py $(BUILD_DIR)/kernel-trace.json $(SITE)/kernel.html
	cp $(BUILD_DIR)/memtrace.json $(BUILD_DIR)/kernel-trace.json $(SITE)/

# ── Dashboard (needs Node; the built page is committed) ──────
dashboard:
	cd dashboard/app && npm ci && npm test && npm run build
	cp dashboard/app/dist/index.html dashboard/memanalyzer_v2.html
	python3 scripts/embed_demo.py

# ── Tests / Analysis / Clean / Help ──────────────────────────
TEST_FLAGS := -g -O2 -fno-builtin -Wall -Wno-unused-result -Wno-use-after-free \
              -Wno-free-nonheap-object

$(BUILD_DIR)/test_canary: tests/test_canary.c $(BUILD_DIR)/memanalyzer.o
	$(CC) $(CFLAGS) -fno-builtin -Wno-use-after-free -o $@ $^ $(LDFLAGS)

# A library built with no knowledge of the engine.
$(BUILD_DIR)/libbuggy.so: tests/libbuggy.c | $(BUILD_DIR)
	$(CC) -g -O2 -fno-builtin -shared -fPIC -o $@ $<

$(BUILD_DIR)/test_shlib: tests/test_shlib.c $(BUILD_DIR)/libbuggy.so $(BUILD_DIR)/memanalyzer.o
	$(CC) $(TEST_FLAGS) -o $@ $< $(BUILD_DIR)/memanalyzer.o -L$(BUILD_DIR) -lbuggy \
	  -Wl,-rpath,'$$ORIGIN' $(LDFLAGS)

$(BUILD_DIR)/test_%: tests/test_%.c $(BUILD_DIR)/memanalyzer.o
	$(CC) $(TEST_FLAGS) -o $@ $^ $(LDFLAGS)

# The same programs without the engine, to preload into.
$(BUILD_DIR)/plain_%: tests/test_%.c | $(BUILD_DIR)
	$(CC) $(TEST_FLAGS) -o $@ $<

$(BUILD_DIR)/plain_shlib: tests/test_shlib.c $(BUILD_DIR)/libbuggy.so
	$(CC) $(TEST_FLAGS) -o $@ $< -L$(BUILD_DIR) -lbuggy -Wl,-rpath,'$$ORIGIN'

TESTS := test_canary test_libc test_crash test_shlib test_guard \
         plain_shlib plain_guard memanalyzer_target target_plain

test: $(addprefix $(BUILD_DIR)/,$(TESTS)) $(BUILD_DIR)/libmemanalyzer.so
	@bash scripts/run_tests.sh

check:
	cppcheck --enable=warning,portability --error-exitcode=1 --inline-suppr \
	  --suppress=missingIncludeSystem -Iengine engine

clean:
	rm -rf $(BUILD_DIR)

help:
	@printf "\n  make              Build the demo\n"
	@printf "  make run          Run demo + refresh dashboard\n"
	@printf "  make lib          Build the engine for your own program\n"
	@printf "  make run-preload  Run the demo under LD_PRELOAD\n"
	@printf "  make dashboard    Rebuild the React dashboard\n"
	@printf "  make test         Run test suite\n"
	@printf "  make check        cppcheck static analysis\n"
	@printf "  make clean        Remove build/\n\n"
