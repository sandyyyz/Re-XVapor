/* arch/loongarch/pci.c: the virtio-pci transport for the generic
 * disk driver (fs/virtio_disk.c) -- the arch_virtio_init/vt_*
 * contract in arch.h.
 *
 * QEMU's loongarch virt has no attachable virtio-mmio device (see
 * docs/FIXES.md b10-7): storage is PCI. The board boots bare-metal
 * -- there is no firmware to enumerate or program the PCI BARs --
 * so this driver does it:
 *
 *   - scans the gpex ECAM window at 0x20000000 (bus 0) for the
 *     transitional virtio-blk (vendor 0x1af4, legacy device id
 *     0x1001 -- non-transitional/modern devices expose 1.0 ids
 *     and the modern register interface, which this driver does
 *     not speak);
 *   - sizes BAR0 (the legacy I/O window, write-all-ones probe),
 *     assigns it the port range at the start of the board's PCI
 *     I/O window (CPU VA 0x18004000 == port 0x4000) and enables
 *     the device (I/O space + bus master: DMA needs it).
 *
 * The register map is then virtio-pci LEGACY (virtio 0.9.5): the
 * same semantics as the mmio legacy map, different offsets, and
 * 8/16-bit register widths (virtio.h; QEMU hw/virtio/virtio-pci.c
 * virtio_ioport_read/write).
 *
 * The queue PFN register implies the virtqueue is one physically
 * CONTIGUOUS region from PFN<<12 (the driver allocates it that
 * way) with the legacy layout (desc, then avail, then used
 * page-aligned) and a FIXED queue size: QUEUE_NUM is read-only
 * here (mmio legacy lets the driver pick; the driver's
 * vt_set_queue_size handles both).
 */
#include "types.h"
#include "arch.h"
#include "memlayout.h"
#include "virtio.h"

/* ---- board constants (QEMU 8.2 hw/loongarch/virt.c) ---- */
#define PCIE_ECAM_BASE   KERNEL_VA(0x20000000ULL)  /* 128MB window */
#define PCI_IO_WINDOW    KERNEL_VA(0x18004000ULL)  /* 0xC000 ports */
#define PCI_IO_PORT_BASE 0x4000   /* window's first port number */

/* pci config offsets */
#define PCI_VID   0x00
#define PCI_DID   0x02
#define PCI_CMD   0x04
#define PCI_BAR0  0x10
#define PCI_CMD_IO      0x1
#define PCI_CMD_MASTER  0x4

/* virtio-pci legacy (virtio 0.9.5) register offsets, as offsets
 * into BAR0 (CPU VA form) */
#define VP_HOST_FEATURES 0x00   /* 32 RO */
#define VP_GUEST_FEATURES 0x04  /* 32 WO */
#define VP_QUEUE_PFN     0x08   /* 32 WO */
#define VP_QUEUE_NUM     0x0c   /* 16 RO: the FIXED queue size */
#define VP_QUEUE_SEL     0x0e   /* 16 WO */
#define VP_QUEUE_NOTIFY  0x10   /* 16 WO */
#define VP_STATUS        0x12   /* 8 RW */
#define VP_ISR           0x13   /* 8 RO, read-to-clear */

/* per-unit BAR0 windows: each disk gets a 0x100-wide port slice
 * of the I/O window (BAR0 sizes 0x80), starting at port 0x4000 */
#define VT_MAX_UNITS 4
#define VT_BAR_STRIDE 0x100

static uint64 vt_bases[VT_MAX_UNITS];  /* CPU VAs of assigned BAR0s */
static int vt_cur;                     /* current register window */

static uint16
cfg16(int dev, int off)
{
  volatile uint16 *p = (uint16 *)(PCIE_ECAM_BASE + (dev << 15) + off);
  return *p;
}

static uint32
cfg32(int dev, int off)
{
  volatile uint32 *p = (uint32 *)(PCIE_ECAM_BASE + (dev << 15) + off);
  return *p;
}

static void
cfg16w(int dev, int off, uint16 v)
{
  volatile uint16 *p = (uint16 *)(PCIE_ECAM_BASE + (dev << 15) + off);
  *p = v;
}

static void
cfg32w(int dev, int off, uint32 v)
{
  volatile uint32 *p = (uint32 *)(PCIE_ECAM_BASE + (dev << 15) + off);
  *p = v;
}

void
vt_select(int unit)
{
  if(unit < 0 || unit >= VT_MAX_UNITS || vt_bases[unit] == 0)
    return;                     /* not init'ed: reads return 0 */
  vt_cur = unit;
}

int
arch_virtio_init(int unit)
{
  if(unit < 0 || unit >= VT_MAX_UNITS)
    return 0;
  int found = 0;
  int dev;
  for(dev = 1; dev < 32; dev++) {   /* 0 is the host bridge */
    if(cfg16(dev, PCI_VID) != 0x1af4)
      continue;
    if(cfg16(dev, PCI_DID) != 0x1001)  /* legacy/transitional blk */
      continue;
    if(found < unit) {            /* an earlier unit's device */
      found++;
      continue;
    }
    /* size BAR0 (I/O): write all ones, read the mask back, restore */
    cfg32w(dev, PCI_BAR0, 0xffffffff);
    uint32 mask = cfg32(dev, PCI_BAR0) & ~0x3ULL;
    (void)mask;                       /* 0x80 for virtio-blk; the
                                       * window has plenty */
    cfg32w(dev, PCI_BAR0, 0);

    /* assign this unit's BAR0: port 0x4000 + unit*stride */
    uint32 port = PCI_IO_PORT_BASE + unit * VT_BAR_STRIDE;
    cfg32w(dev, PCI_BAR0, port);
    vt_bases[unit] = PCI_IO_WINDOW + (port - PCI_IO_PORT_BASE);
    vt_cur = unit;                    /* init implies select */

    /* I/O space + bus master (DMA) */
    cfg16w(dev, PCI_CMD, cfg16(dev, PCI_CMD) | PCI_CMD_IO | PCI_CMD_MASTER);
    return 1;
  }
  return 0;
}

uint32
vt_queue_size(uint32 want)
{
  /* pci legacy: QUEUE_NUM is read-only -- the size is the
   * device's own (the ask is ignored); selecting queue 0 first */
  vt_w16(VT_QUEUE_SEL, 0);
  uint32 fixed = vt_r16(VT_QUEUE_NUM);
  (void)want;
  return fixed;
}

/* the register dispatch: width per the legacy map */
#define vt_base vt_bases[vt_cur]

static volatile void *
reg_addr(int reg, int width)
{
  switch(reg) {
  case VT_STATUS:         return (void *)(vt_base + VP_STATUS);
  case VT_HOST_FEATURES:  return (void *)(vt_base + VP_HOST_FEATURES);
  case VT_GUEST_FEATURES: return (void *)(vt_base + VP_GUEST_FEATURES);
  case VT_QUEUE_SEL:      return (void *)(vt_base + VP_QUEUE_SEL);
  case VT_QUEUE_NUM:      return (void *)(vt_base + VP_QUEUE_NUM);
  case VT_QUEUE_NUM_MAX:  return (void *)(vt_base + VP_QUEUE_NUM);
  case VT_QUEUE_PFN:      return (void *)(vt_base + VP_QUEUE_PFN);
  case VT_QUEUE_NOTIFY:   return (void *)(vt_base + VP_QUEUE_NOTIFY);
  default: return 0;
  }
}

uint32
vt_r8(int reg)
{
  volatile uint8 *p = reg_addr(reg, 1);
  return p ? *p : 0;
}

uint32
vt_r16(int reg)
{
  volatile uint16 *p = reg_addr(reg, 2);
  return p ? *p : 0;
}

uint32
vt_r32(int reg)
{
  volatile uint32 *p = reg_addr(reg, 4);
  return p ? *p : 0;
}

void
vt_w8(int reg, uint32 v)
{
  volatile uint8 *p = reg_addr(reg, 1);
  if(p) *p = v;
}

void
vt_w16(int reg, uint32 v)
{
  volatile uint16 *p = reg_addr(reg, 2);
  if(p) *p = v;
}

void
vt_w32(int reg, uint32 v)
{
  volatile uint32 *p = reg_addr(reg, 4);
  if(p) *p = v;
}

void
vt_isr_ack(void)
{
  /* the legacy pci ISR register (0x13) clears on read, and the
   * read is what deasserts the level INTx line (QEMU
   * virtio_ioport_read VIRTIO_PCI_ISR: qatomic_xchg(&vdev->isr, 0)
   * + pci_irq_deassert) */
  (void)*(volatile uint8 *)(vt_base + VP_ISR);
}
