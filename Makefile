CLANG   ?= clang
CC      := gcc
BPFTOOL ?= bpftool
VMLINUX_BTF ?= /sys/kernel/btf/vmlinux

# `uname -m` -> kernel arch name for __TARGET_ARCH_*. Override with `make ARCH=...`.
ARCH ?= $(shell uname -m | sed -e 's/x86_64/x86/' \
				  -e 's/aarch64.*/arm64/' \
				  -e 's/riscv64/riscv/' \
				  -e 's/s390x/s390/' \
				  -e 's/ppc64le/powerpc/' \
				  -e 's/loongarch64/loongarch/')

SRC_DIR   := src
BUILD_DIR := build

BPF_CFLAGS := -target bpf -g -O2 -Wall -D__TARGET_ARCH_$(ARCH) \
	      -I include -I include/bpf-compat -I . \
	      -Wno-compare-distinct-pointer-types \
	      -fms-extensions -Wno-microsoft-anon-tag
CFLAGS     := -g -O2 -Wall -I include -I $(BUILD_DIR) -I $(SRC_DIR)
LDLIBS     := -lbpf -lelf -lz

BPF_OBJ := $(BUILD_DIR)/scx_alas.bpf.o
SKEL    := $(BUILD_DIR)/scx_alas.bpf.skel.h
BIN     := $(BUILD_DIR)/scx_alas
TEST_DECAY := $(BUILD_DIR)/test_decay
TEST_HIST  := $(BUILD_DIR)/test_hist
TEST_CTL   := $(BUILD_DIR)/test_ctl
WAKER   := $(BUILD_DIR)/waker
PROBE   := $(BUILD_DIR)/probe

.PHONY: all clean vmlinux test
all: $(BIN) $(WAKER) $(PROBE)

$(BUILD_DIR):
	mkdir -p $@

# Generated only if missing; `make vmlinux` forces a regenerate. The temp file
# keeps a failed dump from leaving a truncated header.
vmlinux.h:
	$(BPFTOOL) btf dump file $(VMLINUX_BTF) format c > $@.tmp
	mv $@.tmp $@

vmlinux:
	rm -f vmlinux.h
	$(MAKE) vmlinux.h

$(BPF_OBJ): $(SRC_DIR)/scx_alas.bpf.c $(SRC_DIR)/decay.h $(SRC_DIR)/hist.h $(SRC_DIR)/scx_alas.h vmlinux.h $(wildcard include/scx/*.h) | $(BUILD_DIR)
	$(CLANG) $(BPF_CFLAGS) -c $< -o $@

# SCX_OPS_* macros expect the skeleton to be named scx_alas.
$(SKEL): $(BPF_OBJ)
	$(BPFTOOL) gen skeleton $< name scx_alas > $@

$(BIN): $(SRC_DIR)/scx_alas.c $(SRC_DIR)/ctl.h $(SRC_DIR)/hist.h $(SRC_DIR)/scx_alas.h $(SKEL)
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

$(TEST_DECAY): tests/test_decay.c $(SRC_DIR)/decay.h | $(BUILD_DIR)
	$(CC) -g -O2 -Wall -I $(SRC_DIR) $< -o $@ -lm

$(WAKER): tests/waker.c | $(BUILD_DIR)
	$(CC) -g -O2 -Wall $< -o $@

$(PROBE): tests/probe.c | $(BUILD_DIR)
	$(CC) -g -O2 -Wall -pthread $< -o $@

$(TEST_HIST): tests/test_hist.c $(SRC_DIR)/hist.h | $(BUILD_DIR)
	$(CC) -g -O2 -Wall -I $(SRC_DIR) $< -o $@ -lm

$(TEST_CTL): tests/test_ctl.c $(SRC_DIR)/ctl.h | $(BUILD_DIR)
	$(CC) -g -O2 -Wall -I $(SRC_DIR) $< -o $@ -lm

test: $(TEST_DECAY) $(TEST_HIST) $(TEST_CTL)
	./$(TEST_DECAY)
	./$(TEST_HIST)
	./$(TEST_CTL)

clean:
	rm -rf $(BUILD_DIR)
