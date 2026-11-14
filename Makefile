CLANG   ?= clang
CC      := gcc
BPFTOOL ?= bpftool
ARCH    ?= arm64

SRC_DIR   := src
BUILD_DIR := build

BPF_CFLAGS := -target bpf -g -O2 -Wall -D__TARGET_ARCH_$(ARCH) \
	      -I include -I . -Wno-compare-distinct-pointer-types \
	      -fms-extensions -Wno-microsoft-anon-tag
CFLAGS     := -g -O2 -Wall -I include -I $(BUILD_DIR)
LDLIBS     := -lbpf -lelf -lz

BPF_OBJ := $(BUILD_DIR)/scx_alas.bpf.o
SKEL    := $(BUILD_DIR)/scx_alas.bpf.skel.h
BIN     := $(BUILD_DIR)/scx_alas

.PHONY: all clean
all: $(BIN)

$(BUILD_DIR):
	mkdir -p $@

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
