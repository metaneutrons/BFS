# BFS — Build system
#
# Targets:
#   make host-test   — build and run tests on host (macOS/Linux)
#   make amiga       — cross-compile Amiga handler (requires bebbo's gcc)
#   make aros        — cross-compile native AROS x86_64 handler, CLI and test program
#   make aros-ci-test — run the integration test on AROS x86_64 in QEMU
#   make aros-nx-check — compile the handler and bfs with the AROS-NX flags
#   make morphos     — cross-compile the native MorphOS PowerPC handler, bfs and bfs-test
#   make clean

# ── Toolchains ──────────────────────────────────────────────
HOST_CC  = cc
HOST_AR  = ar
AMIGA_CC = m68k-amigaos-gcc
# AROS_ROOT names an AROS-NX checkout with a pc-x86_64 build. Its
# aros-toolchains.lock.toml selects the cross-toolchain, which the aros CLI
# installs and verifies, so compiler and SDK come from one release.
# AROS_TOOLCHAIN and AROS_BUILD override the two halves separately.
AROS_ROOT ?=
AROS_PRESET = pc-x86_64
AROS_TOOLCHAIN ?=
AROS_BUILD ?=
# The linker driver of the installed aros-tools suite, the same that builds
# AROS-NX; the toolchain's own copy is older.
AROS_COLLECT ?= aros-collect
GCOVR    = gcovr
GCOV     = gcov
BFS_VERSION = $(strip $(shell cat version.txt))

# ── Flags ───────────────────────────────────────────────────
INCLUDES = -I include -I tests

HOST_CFLAGS  = -std=c99 -Wall -Wextra -Werror -g -O2 -pthread \
               $(INCLUDES) -DBFS_HOST=1 -D_POSIX_C_SOURCE=200809L
AMIGA_PREFIX = $(shell brew --prefix amiga-gcc 2>/dev/null || echo /opt/homebrew/opt/amiga-gcc)/m68k-amigaos
# Compiler flags are split as docs/compiler-flags.md describes: the BFS_*
# definitions and include paths are required by every build, the rest is the
# policy of BFS's own builds. These reject every warning. The handler runs on a
# 128 KiB stack shared by the packet frame and the whole core call chain; a
# filesystem state on the stack once overflowed it.
AMIGA_STRICT_WARNINGS = -Wall -Wextra -Werror -Wframe-larger-than=16384
# Test programs, probes and benchmarks pass C strings to dos.library directly;
# the NDK declares those parameters unsigned (STRPTR). The handler and bfs
# convert at that boundary instead (src/amiga/dos_string.h).
AMIGA_WARNINGS = $(AMIGA_STRICT_WARNINGS) -Wno-pointer-sign
AMIGA_CFLAGS = -std=c99 $(AMIGA_STRICT_WARNINGS) -O2 -m68020 -noixemul -fomit-frame-pointer \
               -Isrc/amiga $(INCLUDES) -DBFS_AMIGA=1 \
               -I$(AMIGA_PREFIX)/ndk-include
AROS_CC = $(AROS_TOOLCHAIN)/bin/clang
AROS_LD = $(AROS_TOOLCHAIN)/bin/ld.lld
AROS_SYSROOT = $(AROS_BUILD)/SYS/Developer
# What any AROS build of the handler and bfs must set: the AROS SDK headers
# need GNU C, -std=gnu99 or later.
AROS_REQUIRED_CFLAGS = -iquote src/amiga -I include \
              -DBFS_AROS=1 -DBFS_VERSION=\"$(BFS_VERSION)\"
AROS_CFLAGS = --target=x86_64-unknown-aros --sysroot=$(AROS_SYSROOT) \
              -std=gnu99 -O2 -Wall -Wextra -Werror \
              -ffreestanding -fno-builtin -fno-stack-protector -fno-common \
              -I$(AROS_BUILD)/SDK/include $(AROS_REQUIRED_CFLAGS)
# The flags AROS-NX builds programs and disk handlers with, taken from the
# compile_commands.json of its pc-x86_64 build (AROS-NX 74c85fa, September
# 2026), plus -Werror for this check only. AROS-NX itself never uses -Werror.
AROS_NX_CFLAGS = --target=x86_64-unknown-aros -DAMIGA=1 -D_AMIGA=1 -D__AROS__=1 \
              -D__AROS_VERSION__=1 -I$(AROS_BUILD)/GENINCDIR \
              -I$(AROS_BUILD)/SDK/include/aros/posixc -I$(AROS_BUILD)/SDK/include/aros/stdc \
              -I$(AROS_BUILD)/SDK/include -I$(AROS_ROOT)/compiler/include \
              -I$(AROS_ROOT)/arch/all-native/include -O3 -DNDEBUG --sysroot=$(AROS_SYSROOT) \
              -ffreestanding -fno-builtin -fno-stack-protector -fno-strict-aliasing \
              -fno-common -Wall -Wextra -Wno-unused-parameter -Werror

# ── Sources ─────────────────────────────────────────────────
CORE_SRC = $(wildcard src/core/*.c)
HOST_SRC = $(wildcard src/host/*.c)
CORE_HEADERS = $(wildcard include/*.h)
HOST_HEADERS = $(CORE_HEADERS) $(wildcard tests/*.h)
CORE_SRC_AMIGA = $(filter-out src/core/crc32.c,$(CORE_SRC))
TEST_SRC = $(wildcard tests/test_*.c)
EMU_SRC  = tests/block_device_emu.c

# ── Build dirs ──────────────────────────────────────────────
BUILD_HOST  = build/host
BUILD_AMIGA = build/amiga
AMIGA_PROBE_FILE ?= bfshandler-probe
AMIGA_COMPARE_GUEST_FILE ?= fs-compare-bench
BUILD_AROS = build/aros/pc-x86_64
AROS_SRCS = src/amiga/startup_aros.c src/amiga/handler.c src/amiga/amiga_bio.c \
	src/amiga/heap_aros.c $(CORE_SRC)
AROS_HEADERS = $(wildcard src/amiga/*.h) $(CORE_HEADERS) tools/bfs_command.h
AROS_OBJS = $(patsubst %.c,$(BUILD_AROS)/%.o,$(AROS_SRCS))
AROS_CLI_SRCS = tools/bfs.c tools/bfs_common.c \
	tools/bfs_format.c tools/bfs_snapshot.c tools/bfs_check.c
AROS_CLI_OBJS = $(patsubst %.c,$(BUILD_AROS)/%.o,$(AROS_CLI_SRCS))
AROS_TEST_OBJS = $(BUILD_AROS)/tools/bfs-test.o
AROS_BENCH_OBJS = $(BUILD_AROS)/tools/fs-compare-bench.o
HOST_CORE_OBJS = $(patsubst src/core/%.c,$(BUILD_HOST)/obj/core/%.o,$(CORE_SRC))
HOST_POSIX_OBJ = $(BUILD_HOST)/obj/host/posix_bio.o
HOST_LIB = $(BUILD_HOST)/libbfs.a
FUSE_CFLAGS = $(shell pkg-config --cflags fuse3 2>/dev/null)
FUSE_LIBS = $(shell pkg-config --libs fuse3 2>/dev/null)
BFS_WITH_FUSE ?= $(shell pkg-config --exists fuse3 && echo 1)
BFS_FUSE_SRC =
BFS_FUSE_FLAGS =
ifeq ($(BFS_WITH_FUSE),1)
BFS_FUSE_SRC = src/fuse/bfs_fuse.c
BFS_FUSE_FLAGS = -DBFS_FUSE_ENABLED $(FUSE_CFLAGS)
endif
CONFORMANCE_CORE = $(BUILD_HOST)/bfs-conformance-core
CONFORMANCE_POSIX = $(BUILD_HOST)/bfs-conformance-posix
CONFORMANCE_FIXTURE = $(BUILD_HOST)/conformance-fixture-writer

# ── Test binaries ───────────────────────────────────────────
TEST_BINS = $(patsubst tests/test_%.c,$(BUILD_HOST)/test_%,$(TEST_SRC))
AMIGA_ENDIAN_TEST_BIN = $(BUILD_HOST)/test_endian_amiga_profile
# The write probe's sidecar oracles, built as the Amiga write-probe handler is.
WRITE_PROBE_FLAGS = -DBFS_PERF_WRITE_DETAIL=1 -DBFS_PERF_CRC_SAMPLE_STRIDE=1
WRITE_PROBE_TEST_BIN = $(BUILD_HOST)/test_perf_probe_write
HOST_TEST_BINS = $(TEST_BINS) $(AMIGA_ENDIAN_TEST_BIN) $(AROS_DOS_NAME_TEST_BIN) $(WRITE_PROBE_TEST_BIN)
AROS_DOS_NAME_TEST_BIN = $(BUILD_HOST)/test_dos_name_aros_profile

# ── Phony targets ───────────────────────────────────────────
.PHONY: setup check repository-audit quality-gates shellcheck actionlint secrets-scan analyze \
	codacy-setup codacy-check \
	host-test coverage sanitize amiga aros aros-ci-test aros-nx-check aros-nx-check-sources morphos \
	amiga-stresstest clean tools stress-test bench release \
	conformance conformance-test linux-qualification-fast linux-qualification-soak \
	linux-qualification-soak-preflight linux-qualification-soak-verify qualification-tests \
	fault-qualification fault-qualification-verify amiga-fs-compare-bench aros-fs-compare-bench amiga-sfs-quick-format amiga-fs-profile-bench amiga-pc-profile \
	core-workload-profile \
	amiga-perf-probe-handler amiga-write-perf-probe-handler amiga-write-fs-compare-bench \
	amiga-trace-handler amiga-trace-guest amiga-trace-capture trace-scenarios exall-capture

.PHONY: fuse

fuse:
	@pkg-config --exists fuse3 || { echo "libfuse3 development files are required" >&2; exit 1; }
	@$(MAKE) --always-make BFS_WITH_FUSE=1 $(BUILD_HOST)/bfs

.PHONY: fuse-test

fuse-test: fuse conformance $(CONFORMANCE_FIXTURE)
	@test -c /dev/fuse || { echo "/dev/fuse is required for FUSE qualification" >&2; exit 1; }
	@command -v fusermount3 >/dev/null 2>&1 || { echo "fusermount3 is required" >&2; exit 1; }
	@python3 tests/fuse/test_fuse_mount.py

qualification-tests: $(BUILD_HOST)/bfs $(CONFORMANCE_FIXTURE) $(BUILD_HOST)/test_crash_inject \
		$(BUILD_HOST)/test_posix_faults
	@python3 -m unittest discover -s tests/qualification -p 'test_*.py' -v

fault-qualification: qualification-tests
	@test -n "$(OUTPUT)" || { echo "OUTPUT is required" >&2; exit 2; }
	@python3 tests/qualification/fault_campaign.py --output "$(OUTPUT)"
	@$(MAKE) fault-qualification-verify OUTPUT="$(OUTPUT)"

fault-qualification-verify:
	@test -n "$(OUTPUT)" || { echo "OUTPUT is required" >&2; exit 2; }
	@python3 tests/qualification/verify_fault_campaign.py --output "$(OUTPUT)"

# The host test binaries are built first: the qualification times running
# them, and building every binary one after another no longer fits its limit.
linux-qualification-fast: fuse conformance tools $(CONFORMANCE_FIXTURE) qualification-tests \
		$(HOST_TEST_BINS)
	@test -c /dev/fuse || { echo "/dev/fuse is required for M7 qualification" >&2; exit 1; }
	@command -v fusermount3 >/dev/null 2>&1 || { echo "fusermount3 is required" >&2; exit 1; }
	@python3 tests/qualification/linux_qualification.py \
		--output build/linux-qualification/fast.json

linux-qualification-soak: fuse conformance tools $(CONFORMANCE_FIXTURE) qualification-tests
	@test -n "$(APPROVAL_REFERENCE)" || { echo "APPROVAL_REFERENCE is required" >&2; exit 2; }
	@test -n "$(OUTPUT)" || { echo "OUTPUT is required" >&2; exit 2; }
	@test -c /dev/fuse || { echo "/dev/fuse is required for M7 soak" >&2; exit 1; }
	@command -v fusermount3 >/dev/null 2>&1 || { echo "fusermount3 is required" >&2; exit 1; }
	@python3 tests/qualification/fuse_soak.py --output "$(OUTPUT)" \
		--approval-reference "$(APPROVAL_REFERENCE)" \
		$(if $(IMAGE_DIRECTORY),--image-directory "$(IMAGE_DIRECTORY)") $(SOAK_ARGS)
	@$(MAKE) linux-qualification-soak-verify OUTPUT="$(OUTPUT)"

linux-qualification-soak-preflight: fuse conformance tools $(CONFORMANCE_FIXTURE) qualification-tests
	@rm -rf build/linux-qualification/soak-preflight
	@python3 tests/qualification/fuse_soak.py \
		--output build/linux-qualification/soak-preflight \
		--preflight --duration-seconds 30
	@$(MAKE) linux-qualification-soak-verify OUTPUT=build/linux-qualification/soak-preflight

linux-qualification-soak-verify:
	@test -n "$(OUTPUT)" || { echo "OUTPUT is required" >&2; exit 2; }
	@python3 tests/qualification/verify_fuse_soak.py --output "$(OUTPUT)"

.PHONY: fuse-analyze

fuse-analyze:
	@pkg-config --exists fuse3 || { echo "libfuse3 development files are required" >&2; exit 1; }
	@clang --analyze -Xanalyzer -analyzer-output=text \
		-std=c99 -Wall -Wextra -Werror -pthread $(INCLUDES) \
		-DBFS_HOST=1 -D_POSIX_C_SOURCE=200809L $(FUSE_CFLAGS) \
		$(CORE_SRC) $(HOST_SRC) src/fuse/bfs_fuse.c

setup:
	@command -v lefthook >/dev/null 2>&1 || { \
		echo "lefthook is required (brew install lefthook)" >&2; exit 1; }
	@command -v gitleaks >/dev/null 2>&1 || { \
		echo "gitleaks is required (brew install gitleaks)" >&2; exit 1; }
	@lefthook install

check: repository-audit quality-gates shellcheck actionlint secrets-scan analyze host-test

repository-audit:
	@tools/check-no-binaries.sh
	@tools/check-actions-pinned.sh

quality-gates:
	@tests/quality/test-gates.sh
	@python3 -m unittest discover -s tests/quality -p 'test_*.py' -v
	@lefthook validate

# Evidence bundles hold frozen, checksummed copies of scripts as they ran.
shellcheck:
	@shellcheck -x $$(git ls-files '*.sh' ':(exclude)docs/qualification/evidence/**')

actionlint:
	@actionlint

secrets-scan:
	@gitleaks git --redact --verbose .

# Local approximation of the Codacy pull request gate (see CONTRIBUTING.md).
# codacy-setup needs network access once; codacy-check runs offline.
CODACY_PROVISION_FILES = .codacy/codacy.config.json tools/codacy-new-issues.py tools/bfs-test.c \
	tools/check-no-binaries.sh .github/workflows/ci.yml README.md

codacy-setup:
	@command -v npm >/dev/null 2>&1 || { echo "npm is required (brew install node)" >&2; exit 1; }
	@npm ci --prefix tools/codacy --no-fund --no-audit
	@python3 tools/codacy-new-issues.py --setup $(CODACY_PROVISION_FILES)

codacy-check:
	@python3 tools/codacy-new-issues.py $(if $(CODACY_BASE),--base $(CODACY_BASE))

analyze:
	@clang --analyze -Xanalyzer -analyzer-output=text \
		-std=c99 -Wall -Wextra -Werror -pthread $(INCLUDES) \
		-DBFS_HOST=1 -D_POSIX_C_SOURCE=200809L $(CORE_SRC) $(HOST_SRC) \
		tools/bfs-conformance-core.c tools/bfs-conformance-posix.c $(EMU_SRC)

host-test: $(HOST_TEST_BINS)
	@echo "=== Running tests ==="
	@fail=0; \
	for t in $(notdir $(HOST_TEST_BINS)); do \
		echo "--- $(BUILD_HOST)/$$t ---"; \
		(cd $(BUILD_HOST) && ./$$t) || fail=1; \
	done; \
	if [ $$fail -eq 0 ]; then echo "\n=== ALL TESTS PASSED ==="; \
	else echo "\n=== SOME TESTS FAILED ===" && exit 1; fi

coverage:
	@rm -rf build/coverage build/coverage.xml
	@$(MAKE) host-test BUILD_HOST=build/coverage \
		HOST_CFLAGS='-std=c99 -Wall -Wextra -Werror -g -O0 -pthread --coverage $(INCLUDES) -DBFS_HOST=1 -D_POSIX_C_SOURCE=200809L'
	@$(GCOVR) --root . --filter src/core --exclude-unreachable-branches \
		--merge-mode-functions=separate \
		--gcov-executable $(GCOV) \
		--gcov-ignore-parse-errors=suspicious_hits.warn_once_per_file \
		--fail-under-line 85 --print-summary --xml-pretty --output build/coverage.xml \
		build/coverage

sanitize:
	@rm -rf build/sanitize
	@$(MAKE) host-test BUILD_HOST=build/sanitize \
		HOST_CFLAGS='-std=c99 -Wall -Wextra -Werror -g -O1 -pthread \
		-fno-omit-frame-pointer -fsanitize=address,undefined $(INCLUDES) \
		-DBFS_HOST=1 -D_POSIX_C_SOURCE=200809L'

tools: $(BUILD_HOST)/bfs $(TRACE_IMAGE_TOOL)

conformance: $(CONFORMANCE_CORE) $(CONFORMANCE_POSIX)

conformance-test: conformance tools $(CONFORMANCE_FIXTURE)

	@python3 -m unittest discover -s tests/conformance -p 'test_*.py' -v

$(CONFORMANCE_CORE): tools/bfs-conformance-core.c $(HOST_LIB) $(HOST_POSIX_OBJ) $(CORE_HEADERS)
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $< $(HOST_POSIX_OBJ) $(HOST_LIB)

$(CONFORMANCE_POSIX): tools/bfs-conformance-posix.c
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $<

$(CONFORMANCE_FIXTURE): tests/conformance/fixture_writer.c $(HOST_LIB) $(HOST_POSIX_OBJ) $(CORE_HEADERS)
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $< $(HOST_POSIX_OBJ) $(HOST_LIB)

# The image of the trace scenarios, filled through the core API with no clock.
TRACE_IMAGE_TOOL = $(BUILD_HOST)/bfs-trace-image

$(TRACE_IMAGE_TOOL): tools/bfs-trace-image.c $(HOST_LIB) $(HOST_POSIX_OBJ) $(CORE_HEADERS)
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $< $(HOST_POSIX_OBJ) $(HOST_LIB)

$(BUILD_HOST)/obj/core/%.o: src/core/%.c $(CORE_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -c -o $@ $<

# The disposable Amiga profiler is exercised against the real core on the
# host. These test-only headers model just the Exec/Timer ABI it uses; the
# production handler still compiles against the NDK.
PERF_PROBE_STUB_HEADERS = $(wildcard tests/perf_probe_stubs/exec/*.h) \
	$(wildcard tests/perf_probe_stubs/devices/*.h) \
	$(wildcard tests/perf_probe_stubs/proto/*.h)
$(BUILD_HOST)/test_perf_probe: tests/test_perf_probe.c src/amiga/perf_probe.c \
		src/amiga/perf_probe.h $(CORE_SRC) $(EMU_SRC) $(CORE_HEADERS) \
		src/amiga/write_probe.h $(PERF_PROBE_STUB_HEADERS)
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -DBFS_PERF_PROBE=1 \
		-Itests/perf_probe_stubs -iquote src/amiga -o $@ \
		tests/test_perf_probe.c src/amiga/perf_probe.c $(CORE_SRC) $(EMU_SRC)

$(WRITE_PROBE_TEST_BIN): tests/test_perf_probe.c src/amiga/perf_probe.c \
		src/amiga/perf_probe.h $(CORE_SRC) $(EMU_SRC) $(CORE_HEADERS) \
		src/amiga/write_probe.h $(PERF_PROBE_STUB_HEADERS)
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -DBFS_PERF_PROBE=1 $(WRITE_PROBE_FLAGS) \
		-Itests/perf_probe_stubs -iquote src/amiga -o $@ \
		tests/test_perf_probe.c src/amiga/perf_probe.c $(CORE_SRC) $(EMU_SRC)

$(HOST_POSIX_OBJ): src/host/posix_bio.c $(CORE_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -c -o $@ $<

$(HOST_LIB): $(HOST_CORE_OBJS)
	@mkdir -p $(dir $@)
	$(HOST_AR) rcs $@ $^

$(BUILD_HOST)/bfs: tools/bfs_host.c tools/bfs_host_common.c tools/bfs_host_common.h $(BFS_FUSE_SRC) \
		$(HOST_LIB) $(HOST_POSIX_OBJ) $(CORE_HEADERS)
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) $(BFS_FUSE_FLAGS) -o $@ \
		tools/bfs_host.c tools/bfs_host_common.c $(BFS_FUSE_SRC) \
		$(HOST_POSIX_OBJ) $(HOST_LIB) $(FUSE_LIBS)

$(BUILD_HOST)/test_%: tests/test_%.c $(CORE_SRC) $(EMU_SRC) $(HOST_HEADERS)
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $< $(CORE_SRC) $(EMU_SRC)

# Exercise the Amiga-family compile profile on a little-endian host.  The
# ordinary host test cannot catch a platform macro that disables byte swaps.
$(AMIGA_ENDIAN_TEST_BIN): tests/test_endian.c include/bfs_types.h tests/test_harness.h
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -DBFS_AMIGA=1 -o $@ $<

$(AROS_DOS_NAME_TEST_BIN): tests/test_dos_name.c include/bfs_dos_name.h tests/test_harness.h
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -DBFS_AROS=1 -o $@ $<

$(BUILD_HOST)/test_posix_bio: tests/test_posix_bio.c $(HOST_LIB) $(HOST_POSIX_OBJ) $(HOST_HEADERS)
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $< $(HOST_POSIX_OBJ) $(HOST_LIB)

$(BUILD_HOST)/test_posix_faults: tests/test_posix_faults.c tests/posix_bio_faults.c \
		src/host/posix_bio.c $(HOST_LIB) $(HOST_HEADERS)
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -DBFS_POSIX_BIO_FAULT_TEST -o $@ \
		tests/test_posix_faults.c tests/posix_bio_faults.c src/host/posix_bio.c $(HOST_LIB)

$(BUILD_HOST)/test_fsck: $(BUILD_HOST)/bfs

amiga:
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) $(AMIGA_CFLAGS) -o $(BUILD_AMIGA)/bfshandler \
		$(AMIGA_SRCS) \
		-nostdlib -L$(AMIGA_PREFIX)/libnix/lib -L$(AMIGA_PREFIX)/lib -lamiga -lgcc -lnix -s

# Instrumented handler for disposable emulator profiling only. Never a release artifact.
amiga-perf-probe-handler:
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) $(AMIGA_CFLAGS) -DBFS_PERF_PROBE=1 $(AMIGA_WRITE_PROBE_FLAGS) -o $(BUILD_AMIGA)/$(AMIGA_PROBE_FILE) \
		$(AMIGA_SRCS) src/amiga/perf_probe.c \
		-nostdlib -L$(AMIGA_PREFIX)/libnix/lib -L$(AMIGA_PREFIX)/lib -lamiga -lgcc -lnix -s

# Handler with the event trace (BFS_TRACE, docs/exall-trace.md) for the trace
# scenarios and for real-use capture. Built with the flags of `make amiga`; never a
# release artifact. Without the flag the handler is byte-identical to `make amiga`.
BFS_TRACE_HANDLER = $(BUILD_AMIGA)/bfshandler-trace
BFS_TRACE_GUEST = $(BUILD_AMIGA)/bfs-test-trace

amiga-trace-handler:
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) $(AMIGA_CFLAGS) -DBFS_TRACE=1 -o $(BFS_TRACE_HANDLER) \
		$(AMIGA_SRCS) src/amiga/trace.c \
		-nostdlib -L$(AMIGA_PREFIX)/libnix/lib -L$(AMIGA_PREFIX)/lib -lamiga -lgcc -lnix -s

# The guest that drains the trace during a real-use capture (emulator-test/exall-capture.sh).
BFS_TRACE_CAPTURE = $(BUILD_AMIGA)/bfs-trace-capture

amiga-trace-capture:
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) $(AMIGA_TEST_TOOL_FLAGS) -o $(BFS_TRACE_CAPTURE) tools/bfs-trace-capture.c \
		$(AMIGA_TOOL_LDFLAGS)

# The guest with the trace scenarios of tools/bfs-test-cases.def.
amiga-trace-guest:
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) $(AMIGA_TEST_TOOL_FLAGS) -DBFS_TRACE_SCENARIOS=1 \
		-o $(BFS_TRACE_GUEST) tools/bfs-test.c $(AMIGA_TOOL_LDFLAGS)

# The trace scenarios in FS-UAE on the AROS ROM (docs/exall-trace.md). TRACE_SCENARIO_ARGS
# is passed on, for example "--repeat 2" or "--lane kickstart".
TRACE_SCENARIO_ARGS ?=

trace-scenarios: amiga-trace-handler amiga-trace-guest $(TRACE_IMAGE_TOOL)
	@emulator-test/trace-scenarios.sh $(TRACE_SCENARIO_ARGS)

# Real-use capture, local only (emulator-test/exall-capture.sh names what it needs).
# CAPTURE_ARGS is passed on: "--selftest" runs it headless and checks that it works.
CAPTURE_ARGS ?=

exall-capture: amiga-trace-handler amiga-trace-capture $(TRACE_IMAGE_TOOL)
	@emulator-test/exall-capture.sh $(CAPTURE_ARGS)

amiga-write-perf-probe-handler: AMIGA_WRITE_PROBE_FLAGS = $(WRITE_PROBE_FLAGS)
amiga-write-perf-probe-handler: AMIGA_PROBE_FILE = bfshandler-write-probe
amiga-write-perf-probe-handler: amiga-perf-probe-handler

amiga-write-fs-compare-bench: AMIGA_WRITE_GUEST_FLAGS = -DBFS_PERF_CRC_SAMPLE_STRIDE=1
amiga-write-fs-compare-bench: AMIGA_COMPARE_GUEST_FILE = fs-compare-write-bench
amiga-write-fs-compare-bench: amiga-fs-compare-bench

aros:
	@toolchain="$(AROS_TOOLCHAIN)"; build="$(AROS_BUILD)"; \
	if [ -n "$(AROS_ROOT)" ]; then \
		[ -n "$$build" ] || build="$(AROS_ROOT)/build/$(AROS_PRESET)"; \
		if [ -z "$$toolchain" ]; then \
			(cd "$(AROS_ROOT)" && aros toolchain install --preset $(AROS_PRESET) >/dev/null) || exit 2; \
			toolchain=$$(cd "$(AROS_ROOT)" && aros toolchain path --preset $(AROS_PRESET)) || exit 2; \
		fi; \
	fi; \
	if [ -z "$$toolchain" ] || [ ! -d "$$build/SDK/include" ]; then \
		echo "make aros needs AROS_ROOT: an AROS-NX checkout with a $(AROS_PRESET) build" >&2; \
		exit 2; \
	fi; \
	$(MAKE) $(BUILD_AROS)/bfshandler $(BUILD_AROS)/bfs $(BUILD_AROS)/bfs-test \
		AROS_TOOLCHAIN="$$toolchain" AROS_BUILD="$$build"

# The handler starts as a DOS process, so it has its own entry, its own heap
# (heap_aros.c) and the static C library. Commands use the standard startup,
# which opens their libraries, including the C library, through autoinit.
AROS_BUILTINS = $(AROS_TOOLCHAIN)/lib/clang/11.0.0/lib/aros/libclang_rt.builtins-x86_64.a
AROS_HANDLER_LIBS = $(AROS_SYSROOT)/lib/libamiga.a $(AROS_SYSROOT)/lib/libarossupport.a \
	$(AROS_SYSROOT)/lib/libdos.a $(AROS_SYSROOT)/lib/libexec.a \
	$(AROS_SYSROOT)/lib/libstdc.static.a $(AROS_BUILTINS)
AROS_COMMAND_LIBS = $(AROS_SYSROOT)/lib/startup.o $(AROS_SYSROOT)/lib/libamiga.a \
	$(AROS_SYSROOT)/lib/libarossupport.a $(AROS_SYSROOT)/lib/libdos.a \
	$(AROS_SYSROOT)/lib/liblibinit.a $(AROS_SYSROOT)/lib/libautoinit.a \
	$(AROS_SYSROOT)/lib/libstdc.a $(AROS_SYSROOT)/lib/libexec.a $(AROS_BUILTINS)

$(BUILD_AROS)/%.o: %.c $(AROS_HEADERS)
	@mkdir -p $(dir $@)
	$(AROS_CC) $(AROS_CFLAGS) -c -o $@ $<

# The test and benchmark programs pass C strings to dos.library directly
# (see AMIGA_WARNINGS).
$(AROS_TEST_OBJS) $(AROS_BENCH_OBJS): AROS_CFLAGS += -Wno-pointer-sign

$(BUILD_AROS)/bfshandler: $(AROS_OBJS)
	$(AROS_COLLECT) --ld "$(AROS_LD)" -- -r --sysroot="$(AROS_SYSROOT)" \
		$(AROS_OBJS) -o $@ $(AROS_HANDLER_LIBS)

$(BUILD_AROS)/bfs: $(AROS_CLI_OBJS)
	$(AROS_COLLECT) --ld "$(AROS_LD)" -- -r --sysroot="$(AROS_SYSROOT)" \
		$(AROS_CLI_OBJS) -o $@ $(AROS_COMMAND_LIBS)

# The relative filesystem benchmark on AROS x86_64 (emulator-test/aros-fs-matrix.py);
# AROS_TOOLCHAIN and AROS_BUILD as for make aros.
aros-fs-compare-bench: $(BUILD_AROS)/fs-compare-bench

$(BUILD_AROS)/fs-compare-bench: $(AROS_BENCH_OBJS)
	$(AROS_COLLECT) --ld "$(AROS_LD)" -- -r --sysroot="$(AROS_SYSROOT)" \
		$(AROS_BENCH_OBJS) -o $@ $(AROS_COMMAND_LIBS)

$(BUILD_AROS)/bfs-test: $(AROS_TEST_OBJS)
	$(AROS_COLLECT) --ld "$(AROS_LD)" -- -r --sysroot="$(AROS_SYSROOT)" \
		$(AROS_TEST_OBJS) -o $@ $(AROS_COMMAND_LIBS)

# The integration test on AROS x86_64: the AROS-NX boot ISO of AROS_ROOT,
# extended by the handler, a Mountlist and the test program, in QEMU.
# Compile the handler and bfs as an AROS-NX package build would, with its
# flags and -Werror (docs/compiler-flags.md). Needs AROS_ROOT, an AROS-NX
# checkout with a pc-x86_64 build; AROS_TOOLCHAIN and AROS_BUILD as for make aros.
AROS_NX_CHECK_SRCS = $(filter-out tools/bfs-test.c,$(AROS_SRCS) $(AROS_CLI_SRCS))

aros-nx-check:
	@toolchain="$(AROS_TOOLCHAIN)"; build="$(or $(AROS_BUILD),$(AROS_ROOT)/build/$(AROS_PRESET))"; \
	if [ -n "$(AROS_ROOT)" ] && [ -z "$$toolchain" ]; then \
		(cd "$(AROS_ROOT)" && aros toolchain install --preset $(AROS_PRESET) >/dev/null) || exit 2; \
		toolchain=$$(cd "$(AROS_ROOT)" && aros toolchain path --preset $(AROS_PRESET)) || exit 2; \
	fi; \
	if [ -z "$(AROS_ROOT)" ] || [ -z "$$toolchain" ] || [ ! -d "$$build/SDK/include" ]; then \
		echo "make aros-nx-check needs AROS_ROOT: an AROS-NX checkout with a $(AROS_PRESET) build" >&2; \
		exit 2; \
	fi; \
	$(MAKE) --no-print-directory aros-nx-check-sources AROS_TOOLCHAIN="$$toolchain" AROS_BUILD="$$build"

aros-nx-check-sources:
	@for source in $(AROS_NX_CHECK_SRCS); do \
		$(AROS_CC) $(AROS_NX_CFLAGS) $(AROS_REQUIRED_CFLAGS) -fsyntax-only "$$source" || exit 1; \
	done
	@echo "AROS-NX flags: $(words $(AROS_NX_CHECK_SRCS)) sources compile without warnings."

aros-ci-test: aros $(BUILD_HOST)/bfs
	python3 emulator-test/aros-ci-test.py \
		--iso "$(or $(AROS_ISO),$(or $(AROS_BUILD),$(AROS_ROOT)/build/$(AROS_PRESET))/aros-x86_64-pc.iso)" \
		--handler $(BUILD_AROS)/bfshandler --test-binary $(BUILD_AROS)/bfs-test \
		--bfs $(BUILD_HOST)/bfs

# ── Native MorphOS (PowerPC) ────────────────────────────────
# MORPHOS_CC is the cross compiler of github.com/metaneutrons/morphos-cross with
# the MorphOS SDK installed (ppc-morphos-gcc on PATH, or set MORPHOS_CC). The
# handler starts as a DOS process without a C runtime: it has its own entry
# (startup_morphos.c, linked first), its heap through exec (heap_aros.c) and no
# startup file. Commands use the standard startup of the libnix flavour.
# The MorphOS linker writes the relocatable ELF that MorphOS loads. Compiling
# and linking is no qualification: docs/morphos-build.md lists what the build
# does not show.
MORPHOS_CC ?= ppc-morphos-gcc
BUILD_MORPHOS = build/morphos
MORPHOS_CFLAGS = -std=c99 $(AMIGA_STRICT_WARNINGS) -O2 -noixemul \
                 -iquote src/amiga -I include -DBFS_MORPHOS=1 \
                 -DBFS_VERSION=\"$(BFS_VERSION)\"
MORPHOS_HANDLER_SRCS = src/amiga/startup_morphos.c src/amiga/handler.c \
	src/amiga/amiga_bio.c src/amiga/heap_aros.c $(CORE_SRC)
MORPHOS_HANDLER_OBJS = $(patsubst %.c,$(BUILD_MORPHOS)/%.o,$(MORPHOS_HANDLER_SRCS))
MORPHOS_CLI_OBJS = $(patsubst %.c,$(BUILD_MORPHOS)/%.o,$(AROS_CLI_SRCS))
MORPHOS_TEST_OBJS = $(BUILD_MORPHOS)/tools/bfs-test.o

morphos:
	@command -v $(MORPHOS_CC) >/dev/null 2>&1 || { \
		echo "make morphos needs $(MORPHOS_CC) on PATH: the morphos-cross toolchain with the MorphOS SDK installed" >&2; \
		exit 2; }
	@$(MAKE) --no-print-directory $(BUILD_MORPHOS)/bfshandler $(BUILD_MORPHOS)/bfs $(BUILD_MORPHOS)/bfs-test

$(BUILD_MORPHOS)/%.o: %.c $(AROS_HEADERS)
	@mkdir -p $(dir $@)
	$(MORPHOS_CC) $(MORPHOS_CFLAGS) -c -o $@ $<

# The test program passes C strings to dos.library directly (see AMIGA_WARNINGS).
$(MORPHOS_TEST_OBJS): MORPHOS_CFLAGS += -Wno-pointer-sign

$(BUILD_MORPHOS)/bfshandler: $(MORPHOS_HANDLER_OBJS)
	$(MORPHOS_CC) -noixemul -nostartfiles -o $@ $(MORPHOS_HANDLER_OBJS) -s

$(BUILD_MORPHOS)/bfs: $(MORPHOS_CLI_OBJS)
	$(MORPHOS_CC) -noixemul -o $@ $(MORPHOS_CLI_OBJS) -s

$(BUILD_MORPHOS)/bfs-test: $(MORPHOS_TEST_OBJS)
	$(MORPHOS_CC) -noixemul -o $@ $(MORPHOS_TEST_OBJS) -s

amiga-stresstest:
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) $(AMIGA_WARNINGS) -noixemul -m68020 -O2 -I$(AMIGA_PREFIX)/ndk-include \
		-B$(AMIGA_PREFIX)/libnix/lib/ \
		-L$(AMIGA_PREFIX)/libnix/lib -L$(AMIGA_PREFIX)/lib \
		-o $(BUILD_AMIGA)/bfs-stresstest tools/bfs-stresstest.c -lamiga

stress-test: amiga amiga-stresstest
	@chmod +x emulator-test/run-stress.sh
	@emulator-test/run-stress.sh

bench: $(BUILD_HOST)/bench_btree
	@$(BUILD_HOST)/bench_btree

$(BUILD_HOST)/bench_btree: tests/bench_btree.c $(CORE_SRC) $(EMU_SRC)
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $< $(CORE_SRC) $(EMU_SRC)

# Host replica of the AmigaDOS compare workload for deterministic profiling.
core-workload-profile: $(BUILD_HOST)/core-workload
	@tools/core-workload-profile.sh sync
	@tools/core-workload-profile.sh group

$(BUILD_HOST)/core-workload: tools/core-workload.c $(CORE_SRC) $(EMU_SRC)
	@mkdir -p $(BUILD_HOST)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $< $(CORE_SRC) $(EMU_SRC)

clean:
	rm -rf build/ *.img

# ── Release builds (all CPU targets) ───────────────────────
# Shared handler source list — the dev `amiga` target and `release` MUST build
# the same binary, so both use this. The hand-written 68k asm replaces the
# portable C crc32.c (hence CORE_SRC_AMIGA, which filters it out) and libnix's
# memcpy/memset on this slow CPU. memcpy_68k.s provides optimised _memcpy AND
# _memset, so memset_68k.s (which only defines _memset) is deliberately not
# assembled here — assembling both would duplicate _memset.
AMIGA_ASM_SRCS = src/amiga/startup.s src/amiga/crc32_68k.s src/amiga/memcpy_68k.s
AMIGA_SRCS = $(AMIGA_ASM_SRCS) src/amiga/handler.c src/amiga/amiga_bio.c $(CORE_SRC_AMIGA)
AMIGA_LDFLAGS = -nostdlib -L$(AMIGA_PREFIX)/libnix/lib -L$(AMIGA_PREFIX)/lib -lamiga -lgcc -lnix -s
# Release handlers are built for speed: -Os was about 10 % slower on the 68040
# in every measured workload (docs/qualification/bfs-release-flags-pilot-2026-10-10.md).
AMIGA_BASE_FLAGS = -std=c99 $(AMIGA_STRICT_WARNINGS) -O2 -noixemul -fomit-frame-pointer \
                   -Isrc/amiga -I include -I tests -DBFS_AMIGA=1 -I$(AMIGA_PREFIX)/ndk-include
AMIGA_RELEASE_CPUS = 020 030 040 060 080
AMIGA_TOOL_FLAGS = -std=c99 $(AMIGA_STRICT_WARNINGS) -Os -m68020 -noixemul -Isrc/amiga \
			   -I$(AMIGA_PREFIX)/ndk-include \
                   -DBFS_VERSION=\"$(BFS_VERSION)\"
AMIGA_TEST_TOOL_FLAGS = $(AMIGA_TOOL_FLAGS) -Wno-pointer-sign
AMIGA_TOOL_LDFLAGS = -B$(AMIGA_PREFIX)/libnix/lib/ \
                     -L$(AMIGA_PREFIX)/libnix/lib -L$(AMIGA_PREFIX)/lib -lamiga -s
TOOL_SRCS_TEST = tools/bfs-test.c
TOOL_SRCS_BFS = tools/bfs.c tools/bfs_common.c tools/bfs_format.c tools/bfs_snapshot.c tools/bfs_check.c

release:
	@mkdir -p build/release build/link-maps
	@python3 tools/release/build_identity.py begin
	@echo "Building release binaries..."
	@set -e; for cpu in $(AMIGA_RELEASE_CPUS); do \
		echo "  68$$cpu..."; \
		$(AMIGA_CC) $(AMIGA_BASE_FLAGS) -m68$$cpu -o build/release/bfshandler.$$cpu $(AMIGA_SRCS) $(AMIGA_LDFLAGS) \
			-Wl,-Map,build/link-maps/bfshandler.$$cpu.map; \
	done
	@echo "  Tools (68020)..."
	@$(AMIGA_CC) $(AMIGA_TEST_TOOL_FLAGS) \
		-o build/release/bfs-test $(TOOL_SRCS_TEST) $(AMIGA_TOOL_LDFLAGS) -Wl,-Map,build/link-maps/bfs-test.map
	@$(AMIGA_CC) $(AMIGA_TOOL_FLAGS) \
		-o build/release/bfs $(TOOL_SRCS_BFS) $(AMIGA_TOOL_LDFLAGS) -Wl,-Map,build/link-maps/bfs.map
	@cp build/release/bfshandler.020 build/release/bfshandler
	@python3 tools/release/build_identity.py finish
	@echo "Done. Binaries in build/release/"
	@ls -la build/release/

# ── Amiga test binary ───────────────────────────────────────
amiga-test: amiga
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) $(AMIGA_TEST_TOOL_FLAGS) \
		-o $(BUILD_AMIGA)/bfs-test tools/bfs-test.c $(AMIGA_TOOL_LDFLAGS)

# The integration suite installs the same public administration command that
# is shipped in release builds.  Keep a named target so CI, compatibility
# tests, and local invocation cannot silently exercise different binaries.
$(BUILD_AMIGA)/bfs: $(TOOL_SRCS_BFS) tools/bfs_command.h \
		src/amiga/snapshot_protocol.h
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) $(AMIGA_TOOL_FLAGS) \
		-o $@ $(TOOL_SRCS_BFS) $(AMIGA_TOOL_LDFLAGS)

$(BUILD_AMIGA)/compatibility-probe: tests/amiga/compatibility_probe.c include/bfs_diagnostics.h
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) $(AMIGA_TEST_TOOL_FLAGS) -o $@ tests/amiga/compatibility_probe.c $(AMIGA_TOOL_LDFLAGS)

.PHONY: compatibility-test reset-test
compatibility-test: amiga $(BUILD_HOST)/bfs $(BUILD_AMIGA)/bfs $(BUILD_AMIGA)/compatibility-probe
	$(AMIGA_CC) $(AMIGA_TEST_TOOL_FLAGS) \
		-o build/amiga/cli-fixture tests/amiga/cli_fixture.c $(AMIGA_TOOL_LDFLAGS)
	python3 emulator-test/compatibility-test.py

# A keyboard reset must commit what the delayed-commit timer still holds.
# Needs Xvfb and xdotool in addition to fs-uae.
reset-test: amiga $(BUILD_HOST)/bfs
	$(AMIGA_CC) $(AMIGA_TEST_TOOL_FLAGS) \
		-o build/amiga/reset-probe tests/amiga/reset_probe.c $(AMIGA_TOOL_LDFLAGS)
	python3 emulator-test/reset-test.py

# ── CI integration test ─────────────────────────────────────
ci-test: amiga amiga-test $(BUILD_AMIGA)/bfs $(BUILD_HOST)/bfs
	@emulator-test/ci-test.sh

# ── Emulator integration test ───────────────────────────────
emulator-test: ci-test

emulator-test-ci: ci-test

emulator-setup:
	@tools/install-aros-rom.sh build/emulator/aros

amiga-fs-compare-bench:
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) $(AMIGA_WRITE_GUEST_FLAGS) -std=c99 $(AMIGA_WARNINGS) -noixemul -m68020 -O2 \
		-Isrc/amiga \
		-I$(AMIGA_PREFIX)/ndk-include \
		-B$(AMIGA_PREFIX)/libnix/lib/ \
		-L$(AMIGA_PREFIX)/libnix/lib -L$(AMIGA_PREFIX)/lib \
		-o $(BUILD_AMIGA)/$(AMIGA_COMPARE_GUEST_FILE) tools/fs-compare-bench.c -lamiga

# Quick-formats SFS volumes for emulator-test/fs-matrix.sh.
amiga-sfs-quick-format:
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) -std=c99 $(AMIGA_WARNINGS) -noixemul -m68020 -O2 \
		-I$(AMIGA_PREFIX)/ndk-include \
		-B$(AMIGA_PREFIX)/libnix/lib/ \
		-L$(AMIGA_PREFIX)/libnix/lib -L$(AMIGA_PREFIX)/lib \
		-o $(BUILD_AMIGA)/sfs-quick-format tools/sfs-quick-format.c -lamiga

amiga-fs-profile-bench:
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) -std=c99 $(AMIGA_WARNINGS) -noixemul -m68020 -O2 \
		-Isrc/amiga -I$(AMIGA_PREFIX)/ndk-include \
		-B$(AMIGA_PREFIX)/libnix/lib/ \
		-L$(AMIGA_PREFIX)/libnix/lib -L$(AMIGA_PREFIX)/lib \
		-o $(BUILD_AMIGA)/fs-profile-bench tools/fs-profile-bench.c -lamiga

# Statistical 68k PC profiler for emulator-test/pc-profile.sh. Diagnostic only.
amiga-pc-profile:
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) -std=c99 $(AMIGA_WARNINGS) -noixemul -m68020 -O2 \
		-Isrc/amiga -I$(AMIGA_PREFIX)/ndk-include \
		-B$(AMIGA_PREFIX)/libnix/lib/ \
		-L$(AMIGA_PREFIX)/libnix/lib -L$(AMIGA_PREFIX)/lib \
		-o $(BUILD_AMIGA)/fs-pc-profile tools/fs-pc-profile.c -lamiga

amiga-bench:
	@mkdir -p $(BUILD_AMIGA)
	$(AMIGA_CC) $(AMIGA_WARNINGS) -noixemul -m68020 -O2 \
		-I$(AMIGA_PREFIX)/ndk-include \
		-B$(AMIGA_PREFIX)/libnix/lib/ \
		-L$(AMIGA_PREFIX)/libnix/lib -L$(AMIGA_PREFIX)/lib \
		-o $(BUILD_AMIGA)/bfs-bench tools/bfs-bench.c -lamiga
