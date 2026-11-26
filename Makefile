KERNEL_DIR=kernel
USER_DIR := user
BUILD_DIR=build
UTEST_DIR = user/test
UPROGS_LIST = $(BUILD_DIR)/user/uprogs-list.mk

# ---- architecture selection ---------------------------------------------
# ARCH=riscv      (default) full system: kernel + userland + sdcard image
# ARCH=loongarch  bring-up (b10): only the arch skeleton links -- the
#                 generic kernel layer (mm/trap/proc) still carries riscv
#                 assumptions; it migrates onto the arch interface batch
#                 by batch (b10-2..b10-4). `make kernel ARCH=loongarch`
#                 builds the skeleton, `make qemu ARCH=loongarch` boots it.
ARCH ?= riscv

ifeq ($(ARCH),riscv)
CFLAGS_ARCH = -mcmodel=medany -mno-relax -DARCH_RISCV
QEMU = qemu-system-riscv64
QEMU_MACHINE = -machine virt -bios default
QEMU_EXTRA = -device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0
FSIMG = sdcard-rv.img
else ifeq ($(ARCH),loongarch)
# -mno-lsx -mno-lasx: with defaults, gcc vectorizes struct copies
# with LSX (do_clone's trapframe copy came out as xvld) -- the
# kernel never saves/restores user FP/vector state and runs with
# EUEN.SXE/ASXE off, so any vector instruction is a disabled-unit
# exception. (lp64s would forbid FP too, but the toolchain sysroot
# has no lp64s stubs; verified -mno-lsx/-mno-lasx keeps copies on
# plain ld.d/st.d) (b10-6b)
CFLAGS_ARCH = -march=la464 -mabi=lp64d -mno-lsx -mno-lasx -fno-pic -fno-asynchronous-unwind-tables -fno-unwind-tables -DARCH_LOONGARCH
QEMU = qemu-system-loongarch64
# QEMU 8.2 'virt' (Loongson-3A5000/LS7A1000): no SBI/UEFI payload for
# direct kernel boot; -kernel is loaded by the built-in loader and the
# CPU enters in direct address mode. NO virtio-mmio can be attached
# (the platform bus is empty by construction; sysbus devices are not
# user-creatable -- see docs/FIXES.md b10-7), so storage is PCI:
# the transitional device speaks the LEGACY register map our driver
# uses; -net none keeps it at slot 1 INTA (IRQ 16 via the swizzle).
QEMU_MACHINE = -machine virt
QEMU_EXTRA = -device virtio-blk-pci-transitional,drive=x0 -net none
FSIMG = sdcard-loong.img
else
$(error unknown ARCH '$(ARCH)': expected riscv or loongarch)
endif

CFLAGS = -Wall -Werror -O -fno-omit-frame-pointer -ggdb -gdwarf-2 -Wno-error=unused-but-set-variable -Wno-error=format -Wno-error=address
CFLAGS += -MD
CFLAGS += $(CFLAGS_ARCH)
CFLAGS += -ffreestanding -fno-common -nostdlib
CFLAGS += -Iinclude
CFLAGS += $(shell $(CC) -fno-stack-protector -E -x c /dev/null >/dev/null 2>&1 && echo -fno-stack-protector)

# FS_XV6FS = 1
ifdef FS_XV6FS
FSIMG := $(BUILD_DIR)/fs/fs.img
endif
UPROGS =

test: $(UPROGS_TEST)
	@echo "UPROGS_TEST: $(UPROGS_TEST)"
	@echo "UPROGS: $(UPROGS)"
	@echo "BUILD_DIR: $(BUILD_DIR)"
	@echo "USER_DIR: $(USER_DIR)"
	@echo "KERNEL_DIR: $(KERNEL_DIR)"
	@echo "UEXTRA: $(UEXTRA)"
	@echo "UTEST_DIR: $(UTEST_DIR)"
	@echo "ARCH: $(ARCH)"

# Try to infer the correct TOOLPREFIX if not set
ifndef TOOLPREFIX
ifeq ($(ARCH),riscv)
TOOLPREFIX := $(shell if riscv64-unknown-elf-objdump -i 2>&1 | grep 'elf64-big' >/dev/null 2>&1; \
	then echo 'riscv64-unknown-elf-'; \
	elif riscv64-linux-gnu-objdump -i 2>&1 | grep 'elf64-big' >/dev/null 2>&1; \
	then echo 'riscv64-linux-gnu-'; \
	elif riscv64-unknown-linux-gnu-objdump -i 2>&1 | grep 'elf64-big' >/dev/null 2>&1; \
	then echo 'riscv64-unknown-linux-gnu-'; \
	else echo "***" 1>&2; \
	echo "*** Error: Couldn't find a riscv64 version of GCC/binutils." 1>&2; \
	echo "*** To turn off this error, run 'gmake TOOLPREFIX= ...'." 1>&2; \
	echo "***" 1>&2; exit 1; fi)
else ifeq ($(ARCH),loongarch)
# Debian/Ubuntu cross toolchains often ship only the versioned driver
# (loongarch64-linux-gnu-gcc-14, no unversioned alias): probe both
TOOLPREFIX := loongarch64-linux-gnu-
LOONG_CC := $(firstword $(foreach c,loongarch64-linux-gnu-gcc loongarch64-linux-gnu-gcc-14 loongarch64-linux-gnu-gcc-13,\
	$(if $(shell command -v $(c) 2>/dev/null),$(c),)))
ifeq ($(LOONG_CC),)
$(error no loongarch64 cross gcc found -- try: sudo apt-get install gcc-14-loongarch64-linux-gnu)
endif
endif
endif

ifeq ($(ARCH),loongarch)
CC = $(LOONG_CC)
else
CC = $(TOOLPREFIX)gcc
endif
AS = $(TOOLPREFIX)gas
LD = $(TOOLPREFIX)ld
OBJCOPY = $(TOOLPREFIX)objcopy
OBJDUMP = $(TOOLPREFIX)objdump

# $(shell exit 1) only kills the subshell: a failed inference above
# silently produced TOOLPREFIX="" and the build ran on the HOST gcc
# (x86: "unrecognized argument in option -mabi=lp64"). Fail hard on a
# toolchain that cannot target the selected arch.
TOOLCHAIN_MACH := $(shell $(CC) -dumpmachine 2>/dev/null)
ifeq ($(ARCH),riscv)
  ifeq ($(findstring riscv64,$(TOOLCHAIN_MACH)),)
    $(error $(CC) does not target riscv64 (dumpmachine: '$(TOOLCHAIN_MACH)') -- install a riscv64 cross gcc)
  endif
else ifeq ($(ARCH),loongarch)
  ifeq ($(findstring loongarch64,$(TOOLCHAIN_MACH)),)
    $(error $(CC) does not target loongarch64 (dumpmachine: '$(TOOLCHAIN_MACH)') -- try: sudo apt-get install gcc-14-loongarch64-linux-gnu)
  endif
endif

export TOOLPREFIX
export CC
export AS
export LD
export OBJCOPY
export OBJDUMP
export CFLAGS
export UPROGS
export ARCH

.PHONY: all user kernel qemu qemu-gdb clean
.default: kernel

ifeq ($(ARCH),riscv)
# the full system: generic kernel layer + userland + syscall plumbing
all: kernel user syscall_gen
else
# loongarch bring-up: arch skeleton only (no userland yet)
all: kernel
endif

SYSTBL=scripts/syscall.tbl
SYSDECL=kernel/include/sysdecl.h
SYSNUM=kernel/include/sysnum.h
SYSFUNC=kernel/include/sysfunc.h
SYSNAME=kernel/include/sysname.h

USYSPL=user/usys.pl
syscall_gen:
	@echo "Generating syscall files..."
	./scripts/sysgen.sh $(SYSTBL) $(SYSNUM) $(SYSFUNC) $(SYSDECL) $(USYSPL) $(SYSNAME)
	@echo "Generating syscall files done."
ifeq ($(ARCH),riscv)
# the kernel link embeds build/user/initcode (the first-process blob),
# so the user tree builds first; loongarch links without it (b10)
kernel: user syscall_gen
else
kernel:	syscall_gen
endif
	if [ ! -d $(BUILD_DIR) ]; then mkdir $(BUILD_DIR); fi
ifeq ($(ARCH),riscv)
	$(MAKE) -C $(KERNEL_DIR)
else
	$(MAKE) -C $(KERNEL_DIR) ARCH=$(ARCH)
endif

# userland is riscv-only until the loongarch syscall/trampoline layers
# exist (b10-2+): plain-C user programs would compile, but usys.S and
# the initcode blob are riscv asm
ifeq ($(ARCH),riscv)
user: syscall_gen
	if [ ! -d $(BUILD_DIR) ]; then mkdir $(BUILD_DIR); fi
	$(MAKE) -C $(USER_DIR)
endif

clean:
	$(MAKE) -C $(KERNEL_DIR) clean ARCH=$(ARCH)
ifneq ($(ARCH),loongarch)
	$(MAKE) -C $(USER_DIR) clean
endif
	@if [ -d $(BUILD_DIR) ]; then rm -r $(BUILD_DIR); fi


fs.img: $(UPROGS_TEST) $(UEXTRA) $(UPROGS) README
	$(MAKE) -C $(USER_DIR) all
	@mkdir -p build/fs

-include $(BUILD_DIR)/user/uprogs-list.mk

# try to generate a unique GDB port
GDBPORT = $(shell expr `id -u` % 5000 + 25000)
# QEMU's gdb stub command line changed in 0.11
QEMUGDB = $(shell if $(QEMU) -help | grep -q '^-gdb'; \
	then echo "-gdb tcp::$(GDBPORT)"; \
	else echo "-s -p $(GDBPORT)"; fi)

ifndef CPUS
CPUS := 1
endif

# SMP=1 builds the kernel with secondary-hart support (__START_HARTS):
# after the boot hart finishes initialization it starts the remaining
# harts via the SBI HSM extension. Pair with CPUS=<n> for QEMU.
ifdef SMP
ifeq ($(ARCH),riscv)
CFLAGS += -D__START_HARTS
endif
endif


QEMUOPTS = $(QEMU_MACHINE) -kernel $(BUILD_DIR)/kernel/kernel -m 1G -smp $(CPUS) -nographic
QEMUOPTS += -drive file=$(FSIMG),if=none,format=raw,id=x0
QEMUOPTS += $(QEMU_EXTRA)
QEMUOPTS += -no-reboot

qemu:
	$(QEMU) $(QEMUOPTS)

.gdbinit: .gdbinit.tmpl-riscv
	sed "s/:1234/:$(GDBPORT)/" < $^ > $@

qemu-gdb: kernel .gdbinit $(FSIMG)
	@echo "*** Now run 'gdb' in another window." 1>&2
	$(QEMU) $(QEMUOPTS) -S $(QEMUGDB)
