CLANG   ?= clang
CC      := gcc
BPFTOOL ?= bpftool
VMLINUX_BTF ?= /sys/kernel/btf/vmlinux

# Map `uname -m` to the kernel's arch names used by bpf_tracing.h's
# __TARGET_ARCH_* macros. Override with `make ARCH=...`.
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
CFLAGS     := -g -O2 -Wall -I include -I $(BUILD_DIR)
LDLIBS     := -lbpf -lelf -lz

BPF_OBJ := $(BUILD_DIR)/scx_alas.bpf.o
SKEL    := $(BUILD_DIR)/scx_alas.bpf.skel.h
BIN     := $(BUILD_DIR)/scx_alas

.PHONY: all clean vmlinux
all: $(BIN)

$(BUILD_DIR):
	mkdir -p $@

# Generated from the running kernel's BTF only if missing; `make vmlinux`
# forces a regenerate (after a kernel upgrade or on a new machine). Written
# via a temp file so a failed dump doesn't leave a truncated header behind.
vmlinux.h:
	$(BPFTOOL) btf dump file $(VMLINUX_BTF) format c > $@.tmp
	mv $@.tmp $@

vmlinux:
	rm -f vmlinux.h
	$(MAKE) vmlinux.h

$(BPF_OBJ): $(SRC_DIR)/scx_alas.bpf.c vmlinux.h $(wildcard include/scx/*.h) | $(BUILD_DIR)
	$(CLANG) $(BPF_CFLAGS) -c $< -o $@

# Skeleton name must be scx_alas: SCX_OPS_OPEN/LOAD/ATTACH paste it into
# scx_alas__open() etc.
$(SKEL): $(BPF_OBJ)
	$(BPFTOOL) gen skeleton $< name scx_alas > $@

$(BIN): $(SRC_DIR)/scx_alas.c $(SKEL)
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

clean:
	rm -rf $(BUILD_DIR)
