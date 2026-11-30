# ARCH=riscv (default) | loongarch (b33): the toolchain and the
# no-vector flags mirror scripts/run-regression.sh (Ubuntu's
# loongarch cross gcc only exists as the -14 suffix binary, and gcc-14
# auto-vectorizes into LSX which the kernel does not enable)
ARCH ?= riscv
ifeq ($(ARCH),loongarch)
# (:= not ?=: make predefines CC=cc, and ?= would keep the host cc)
CC      := loongarch64-linux-gnu-gcc-14
ARCHCFLAGS := -mno-lsx -mno-lasx
else
CC      := riscv64-linux-gnu-gcc
ARCHCFLAGS :=
endif
CFLAGS  := -static -O2 -w -D_GNU_SOURCE -Isrc $(ARCHCFLAGS)
LDLIBS  := -lm

# timing/support library objects every benchmark links against
LIBSRCS := src/lib_timing.c src/lib_stats.c src/lib_mem.c \
           src/lib_debug.c src/lib_sched.c src/getopt.c \
           src/lib_tcp.c src/lib_udp.c

# portable subset of lmbench 3.0-a9 for the Re-XVapor SD card image;
# skipped components and the reasons are documented in docs/BENCHMARKS.md
BENCHES := lat_syscall lat_pipe lat_proc lat_sig lat_pagefault lat_mmap \
           lat_mem_rd bw_mem bw_pipe bw_file_rd lat_fs mhz lat_ctx lat_fcntl \
           lat_unix bw_unix lat_tcp lat_udp bw_tcp bw_udp lat_connect
EXES    := $(BENCHES:%=build/%) build/hello

all: $(EXES)

build:
	mkdir -p build

build/%: src/%.c $(LIBSRCS) | build
	$(CC) $(CFLAGS) -o $@ $< $(LIBSRCS) $(LDLIBS)

clean:
	rm -rf build

.PHONY: all clean
