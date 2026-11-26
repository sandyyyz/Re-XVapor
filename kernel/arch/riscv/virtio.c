/* arch/riscv/virtio.c: the virtio-mmio transports for the generic
 * disk driver (fs/virtio_disk.c) -- the arch_virtio_init(unit)/
 * vt_select/vt_* contract in arch.h.
 *
 * QEMU's riscv virt exposes the virtio-mmio transports at
 * VIRTIO0 + unit*0x1000; unassigned MMIO reads return 0, so
 * probing a slot without a disk fails harmlessly (unlike
 * loongarch's platform bus, which REJECTS reads -- see
 * arch/loongarch/pci.c).
 *
 * The register map is LEGACY (mmio version 1): 32-bit registers at
 * the offsets in virtio.h, the pre-1.0 queue layout (32-bit PFN)
 * the driver speaks. */
#include "types.h"
#include "arch.h"
#include "virtio.h"

/* per-unit mmio bases: QEMU's riscv virt lays the virtio-mmio
 * slots out contiguously from VIRTIO0 (0x10001000 + unit*0x1000) */
#define VIRTIO_MMIO_STRIDE 0x1000

static uint64 vt_mmio_base;   /* current register window (vt_select) */

#define R(r) ((volatile uint32 *)(vt_mmio_base + (r)))

void
vt_select(int unit)
{
  vt_mmio_base = VIRTIO0 + unit * VIRTIO_MMIO_STRIDE;
}

int
arch_virtio_init(int unit)
{
  /* the window this unit's registers live in (init implies select:
   * the driver's queue setup follows immediately) */
  vt_select(unit);
  /* probe before any setup: without a device every read returns 0,
   * and the queue setup would panic ("no queue 0") while a rw on
   * the ghost device would sleep forever. Tolerate absence (boot
   * without a root fs) instead. Version must be 1 (LEGACY): the
   * register layout below IS the legacy map, and QEMU exposes v1
   * (a v2 device must be rejected, not driven with legacy
   * offsets). */
  if(*R(VIRTIO_MMIO_MAGIC_VALUE) != 0x74726976 ||
     *R(VIRTIO_MMIO_VERSION) != 1 ||
     *R(VIRTIO_MMIO_DEVICE_ID) != 2 ||
     *R(VIRTIO_MMIO_VENDOR_ID) != 0x554d4551)
    return 0;
  return 1;
}

uint32
vt_queue_size(uint32 want)
{
  /* mmio legacy: QUEUE_NUM is writable -- ask for what the driver
   * sized its bookkeeping for, capped by the device maximum */
  uint32 max = *R(VIRTIO_MMIO_QUEUE_NUM_MAX);
  if(max == 0)
    return 0;
  if(want > max)
    want = max;
  *R(VIRTIO_MMIO_QUEUE_NUM) = want;
  return want;
}

/* the mmio transport is 32-bit throughout; the 8/16-bit contract
 * entries land on the same 32-bit registers */
uint32
vt_r8(int reg)
{
  return vt_r32(reg);
}

uint32
vt_r16(int reg)
{
  return vt_r32(reg);
}

uint32
vt_r32(int reg)
{
  /* the register -> offset map (all 32-bit mmio regs) */
  switch(reg) {
  case VT_STATUS:         return *R(VIRTIO_MMIO_STATUS);
  case VT_HOST_FEATURES: return *R(VIRTIO_MMIO_DEVICE_FEATURES);
  case VT_QUEUE_NUM_MAX: return *R(VIRTIO_MMIO_QUEUE_NUM_MAX);
  default: return 0;
  }
}

void
vt_w8(int reg, uint32 v)
{
  vt_w32(reg, v);
}

void
vt_w16(int reg, uint32 v)
{
  vt_w32(reg, v);
}

void
vt_w32(int reg, uint32 v)
{
  switch(reg) {
  case VT_STATUS:         *R(VIRTIO_MMIO_STATUS) = v; break;
  case VT_GUEST_FEATURES: *R(VIRTIO_MMIO_DRIVER_FEATURES) = v; break;
  case VT_GUEST_PAGESZ:   *R(VIRTIO_MMIO_GUEST_PAGE_SIZE) = v; break;
  case VT_QUEUE_SEL:      *R(VIRTIO_MMIO_QUEUE_SEL) = v; break;
  case VT_QUEUE_NUM:      *R(VIRTIO_MMIO_QUEUE_NUM) = v; break;
  case VT_QUEUE_PFN:      *R(VIRTIO_MMIO_QUEUE_PFN) = v; break;
  case VT_QUEUE_NOTIFY:   *R(VIRTIO_MMIO_QUEUE_NOTIFY) = v; break;
  default: break;
  }
}

void
vt_isr_ack(void)
{
  /* mmio splits what pci merges: read the pending bits, write them
   * back to INTERRUPT_ACK -- the write is what lowers the line */
  *R(VIRTIO_MMIO_INTERRUPT_ACK) = *R(VIRTIO_MMIO_INTERRUPT_STATUS) & 0x3;
}
