//
// driver for qemu's virtio disk device: synchronous writes,
// batched requests (see backlog-3).
//
// LEGACY virtqueue semantics, spoken through the arch transport
// contract (arch.h): vt_* registers + arch_virtio_init/vt_queue_size.
// riscv drives virtio-mmio (arch/riscv/virtio.c); loongarch drives
// virtio-pci BAR0 legacy I/O (arch/loongarch/pci.c).
//
// qemu riscv ...  -drive file=fs.img,if=none,format=raw,id=x0 -device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0
// qemu loongarch: -drive file=fs.img,if=none,format=raw,id=x0 -device virtio-blk-pci-transitional,drive=x0
//

#include "types.h"
#include "debug.h"
#include "arch.h"
#include "defs.h"
#include "param.h"
#include "spinlock.h"
#include "virtio.h"
#include "buf.h"

/* the legacy queue register is a single PFN: the whole virtqueue
 * must be ONE physically contiguous region (the linker keeps this
 * static array contiguous; the kernel image loads contiguously).
 * 3 pages cover any queue size up to VQ_MAX: desc (16B/entry) in
 * page 0, avail right after, used page-aligned (legacy layout --
 * QEMU virtio_queue_update_rings). */
#define VQ_MAX 256

/* how many virtio disks the driver manages: unit 0 is the root
 * disk, unit 1+ are the mount(2) batch's extra disks (dev numbers
 * ROOTDEV + unit; the arch transports cap at 4 -- see
 * arch/riscv/virtio.c and arch/loongarch/pci.c) */
#define VIRTIO_MAX_UNITS 4

static struct disk
{
    char pages[3 * PGSIZE];
    uint32 nq;  /* active queue size (transport-chosen: mmio takes
                 * the driver's ask, pci is fixed) */

    // a set (not a ring) of DMA descriptors, with which the
    // driver tells the device where to read and write individual
    // disk operations. there are nq descriptors.
    // most commands consist of a "chain" (a linked list) of a couple of
    // these descriptors.
    struct virtq_desc *desc;

    // a ring in which the driver writes descriptor numbers
    // that the driver would like the device to process.  it only
    // includes the head descriptor of each chain. the ring has
    // NUM elements.
    struct virtq_avail *avail;

    // a ring in which the device writes descriptor numbers that
    // the device has finished processing (just the head of each chain).
    // there are nq used ring entries.
    struct virtq_used *used;

    // our own book-keeping.
    char free[VQ_MAX];  // is a descriptor free?
    uint16 used_idx;    // we've looked this far in used[2..nq].

    // track info about in-flight operations,
    // for use when completion interrupt arrives.
    // indexed by first descriptor index of chain.
    struct
    {
        struct buf *b;
        char status;
    } info[VQ_MAX];

    // disk command headers.
    // one-for-one with descriptors, for convenience.
    struct virtio_blk_req ops[VQ_MAX];

    struct spinlock vdisk_lock;

} __attribute__((aligned(PGSIZE))) disks[VIRTIO_MAX_UNITS];

/* per-unit presence: an absent disk's rw fails fast instead of
 * waiting for an interrupt that never comes (e.g. a boot without
 * the second drive) */
static int disk_present[VIRTIO_MAX_UNITS];

/* dev <-> unit: dev numbers are ROOTDEV + unit (bio's cache key) */
int
virtio_unit_of_dev(uint dev)
{
    if(dev < ROOTDEV || dev >= ROOTDEV + VIRTIO_MAX_UNITS)
        return -1;
    return dev - ROOTDEV;
}

void virtio_disk_init(int unit)
{
    uint32 status = 0;

    if(unit < 0 || unit >= VIRTIO_MAX_UNITS)
        return;
    /* idempotent: sys_mount may call this for an already-up unit
     * (a second mount of the same disk); re-running the setup would
     * reconfigure a live queue */
    if(disk_present[unit])
        return;
    struct disk *d = &disks[unit];

    initlock(&d->vdisk_lock, "virtio_disk");

    /* the arch finds and readies its transport (mmio magic probe
     * on riscv; pci scan + BAR assignment on loongarch): no
     * transport, no disk -- fail the boot's root-fs mount, not the
     * kernel (every rw then fails fast instead of sleeping for an
     * interrupt that never comes) */
    if(!arch_virtio_init(unit)) {
        if(unit == 0)
            Warn("virtio disk not present -- no root fs");
        else
            Log("virtio disk unit %d not present", unit);
        disk_present[unit] = 0;
        return;
    }
    disk_present[unit] = 1;

    // set ACKNOWLEDGE status bit
    status |= VIRTIO_CONFIG_S_ACKNOWLEDGE;
    vt_w8(VT_STATUS, status);

    // set DRIVER status bit
    status |= VIRTIO_CONFIG_S_DRIVER;
    vt_w8(VT_STATUS, status);

    // negotiate features (legacy: no FEATURES_OK handshake needed;
    // harmless where the register exists)
    uint64 features = vt_r32(VT_HOST_FEATURES);
    features &= ~(1 << VIRTIO_BLK_F_RO);
    features &= ~(1 << VIRTIO_BLK_F_SCSI);
    features &= ~(1 << VIRTIO_BLK_F_CONFIG_WCE);
    features &= ~(1 << VIRTIO_BLK_F_MQ);
    features &= ~(1 << VIRTIO_F_ANY_LAYOUT);
    features &= ~(1 << VIRTIO_RING_F_EVENT_IDX);
    features &= ~(1 << VIRTIO_RING_F_INDIRECT_DESC);
    vt_w32(VT_GUEST_FEATURES, features);

    // tell device that feature negotiation is complete.
    status |= VIRTIO_CONFIG_S_FEATURES_OK;
    vt_w8(VT_STATUS, status);

    // tell device we're completely ready.
    status |= VIRTIO_CONFIG_S_DRIVER_OK;
    vt_w8(VT_STATUS, status);

    // mmio-only: the PFN unit size (the pci legacy transport is
    // fixed 4K and ignores this)
    vt_w32(VT_GUEST_PAGESZ, PGSIZE);

    // initialize queue 0.
    vt_w16(VT_QUEUE_SEL, 0);

    // queue size: mmio takes the driver's ask (capped by the
    // device max), pci legacy is fixed -- the transport returns the
    // size the device will actually use
    uint32 qsize = vt_queue_size(NUM);
    if (qsize == 0)
        panic("virtio disk has no queue 0");
    if (qsize > VQ_MAX) {
        Warn("virtio disk queue size %d too large -- no root fs", qsize);
        disk_present[unit] = 0;
        return;
    }
    d->nq = qsize;

    // allocate and zero queue memory.
    // d->desc = kalloc();
    // d->avail = kalloc();
    // d->used = kalloc();
    // if(!d->desc || !d->avail || !d->used)
    //   panic("virtio disk kalloc");
    // memset(d->desc, 0, PGSIZE);
    // memset(d->avail, 0, PGSIZE);
    // memset(d->used, 0, PGSIZE);

    // allocate and zero queue memory.
    memset(d->pages, 0, sizeof(d->pages));

    /* the legacy layout (QEMU virtio_queue_update_rings): the desc
     * table, then the avail ring, then the used ring page-aligned
     * after it -- all relative to the single PFN below. The PFN and
     * every descriptor address are PHYSICAL (arch_kva_to_pa; riscv
     * kernel VAs happen to be physical, loongarch strips the DMW
     * tag). */
    uint64 avail_off = qsize * sizeof(struct virtq_desc);
    uint64 used_off = PGROUNDUP(avail_off + 4 + 2 * qsize);
    d->desc = (struct virtq_desc *)d->pages;
    d->avail = (struct virtq_avail *)(d->pages + avail_off);
    d->used = (struct virtq_used *)(d->pages + used_off);
    vt_w32(VT_QUEUE_PFN, arch_kva_to_pa(d->pages) >> PGSHIFT);

    // all descriptors start out unused.
    for (uint32 i = 0; i < d->nq; i++)
        d->free[i] = 1;

    // the arch trap layer routes the transport's IRQ to
    // virtio_disk_intr (plic/extioi wiring).
}

// find a free descriptor, mark it non-free, return its index.
static int
alloc_desc(struct disk *d)
{
    for (uint32 i = 0; i < d->nq; i++)
    {
        if (d->free[i])
        {
            d->free[i] = 0;
            return i;
        }
    }
    return -1;
}

// mark a descriptor as free.
static void
free_desc(struct disk *d, int i)
{
    if (i >= (int)d->nq)
        panic("free_desc 1");
    if (d->free[i])
        panic("free_desc 2");
    d->desc[i].addr = 0;
    d->desc[i].len = 0;
    d->desc[i].flags = 0;
    d->desc[i].next = 0;
    d->free[i] = 1;
    thread_wakeup_chan(&d->free[0]);
}

// free a chain of descriptors.
static void
free_chain(struct disk *d, int i)
{
    while (1)
    {
        int flag = d->desc[i].flags;
        int nxt = d->desc[i].next;
        free_desc(d, i);
        if (flag & VRING_DESC_F_NEXT)
            i = nxt;
        else
            break;
    }
}

// allocate three descriptors (they need not be contiguous).
// disk transfers always use three descriptors.
static int
alloc_descs(struct disk *d, int *restrict idx, int n)
{
    for (int i = 0; i < n; i++)
    {
        idx[i] = alloc_desc(d);
        if (idx[i] < 0)
        {
            for (int j = 0; j < i; j++)
                free_desc(d, idx[j]);
            return -1;
        }
    }
    return 0;
}

static int
virtio_disk_rw_multiple(struct buf *restrict bufs[], int nbuf, int write)
{
    int unit = virtio_unit_of_dev(bufs[0]->dev);
    if (unit < 0 || !disk_present[unit])
        return -1; /* no such device: fail fast, callers turn this into EIO */
    struct disk *d = &disks[unit];
    /* the register window is a per-arch global shared by all units:
     * select ours. Safe under d->vdisk_lock (every register touch
     * is in a d->vdiosk_lock critical section; units serialize
     * per-unit, and window switches cannot interleave inside one) */
    int ndesc = nbuf + 2;
    if (ndesc > (int)d->nq)
        return -1;

    /* A single virtio request covers nbuf * 512 bytes starting at
     * one sector, so the buffers must map consecutive block
     * numbers. Silently accepting non-consecutive buffers would
     * write every buffer's data to the first buffer's sector. */
    for (int i = 1; i < nbuf; i++)
        if (bufs[i]->blockno != bufs[0]->blockno + i)
            return -1;

    acquire(&d->vdisk_lock);
    /* the vt_* register window is global: switch it to this unit
     * under the unit's lock before any register access (queue
     * notify below, and the ISR ack in the completion path) */
    vt_select(unit);

    // the spec's Section 5.2 says that legacy block operations use
    // three descriptors: one for type/reserved/sector, one for the
    // data, one for a 1-byte status result.

    // allocate the descriptors.
    int idx[VQ_MAX];
    while (1)
    {
        if (alloc_descs(d, idx, ndesc) == 0)
            break;
        /* Descriptors exhausted: in-flight I/O completions (handled in
         * virtio_disk_intr) free their chains and wake us. Dropping
         * the request here silently lost writes. */
        thread_sleep(&d->free[0], &d->vdisk_lock, 0);
    }

    // format the three descriptors.
    // qemu's virtio-blk.c reads them.

    struct virtio_blk_req *buf0 = &d->ops[idx[0]];
    struct virtq_desc *desc;

// if(write)
    //   buf0->type = VIRTIO_BLK_T_OUT; // write the disk
    // else
    //   buf0->type = VIRTIO_BLK_T_IN; // read the disk
    buf0->type = write ? VIRTIO_BLK_T_OUT : // write the disk
                         VIRTIO_BLK_T_IN;       // read the disk
    buf0->sector = bufs[0]->blockno * (BSIZE / 512);

    // first
    desc = &d->desc[idx[0]];
    desc->addr = arch_kva_to_pa(buf0);
    desc->len = sizeof(struct virtio_blk_req);
    desc->flags = VRING_DESC_F_NEXT;
    desc->next = idx[1];

    for (int i = 1; i <= nbuf; i++)
    {
        desc = &d->desc[idx[i]];
        desc->addr = arch_kva_to_pa(bufs[i - 1]->data);
        desc->len = BSIZE;
        desc->flags = write ? 0 :             // device reads b->data
                              VRING_DESC_F_WRITE; // device writes b->data
        desc->flags |= VRING_DESC_F_NEXT;
        desc->next = idx[i + 1];
    }

    // last
    desc = &d->desc[idx[ndesc - 1]];
    desc->addr = arch_kva_to_pa(&d->info[idx[0]].status);
    desc->len = 1;
    desc->flags = VRING_DESC_F_WRITE; // device writes the status
    desc->next = 0;

    /* Record struct buf for virtio_disk_intr(), which clears
     * b->disk and wakes us when the device reports completion. */
    d->info[idx[0]].status = 0xff; // device writes 0 on success
    d->info[idx[0]].b = bufs[0];
    bufs[0]->disk = 1; /* must be set before notify: the completion
                       * interrupt may arrive before we sleep */

    // tell the device the first index in our chain of descriptors.
    d->avail->ring[d->avail->idx % d->nq] = idx[0];

    __sync_synchronize();

    // tell the device another avail ring entry is available.
    d->avail->idx += 1; // not % NUM ...

    __sync_synchronize();

    vt_w16(VT_QUEUE_NOTIFY, 0); // value is queue number

    // Wait for virtio_disk_intr() to say request has finished.
    // Writes must be synchronous as well: bio's bwrite ignores errors,
    // and returning before completion let later reads race the write
    // (and the old async path relied on the interrupt to free the
    // chain, which starved when NUM descriptors ran out).
    while (bufs[0]->disk == 1)
        thread_sleep(bufs[0], &d->vdisk_lock, 0);

    int res = -(d->info[idx[0]].status != 0);
    free_chain(d, idx[0]);

    release(&d->vdisk_lock);
    return res;
}



int virtio_disk_rw(struct buf *b, int write)
{
    return virtio_disk_rw_multiple(&b, 1, write);
}

/* Batch a run of consecutive 512-byte buffers into one virtio
 * request (one sleep/interrupt round-trip instead of n). The
 * buffers must map consecutive block numbers; validated inside. */
int virtio_disk_rw_bufs(struct buf *bufs[], int n, int write)
{
    return virtio_disk_rw_multiple(bufs, n, write);
}

void virtio_disk_intr(void)
{
  /* any unit's line can raise this (the arch dispatch cannot tell
   * the disks apart): walk every present unit's used ring -- the
   * one that did not interrupt simply has no new entries */
  for(int unit = 0; unit < VIRTIO_MAX_UNITS; unit++) {
    if(!disk_present[unit])
      continue;
    struct disk *d = &disks[unit];
    acquire(&d->vdisk_lock);
    vt_select(unit);

    // the device won't raise another interrupt until we tell it
    // we've seen this interrupt, which the following line does.
    // this may race with the device writing new entries to
    // the "used" ring, in which case we may process the new
    // completion entries in this interrupt, and have nothing to do
    // in the next interrupt, which is harmless.
    vt_isr_ack();

    __sync_synchronize();

    // the device increments d->used->idx when it
    // adds an entry to the used ring.

    while (d->used_idx != d->used->idx)
    {
        __sync_synchronize();
        int id = d->used->ring[d->used_idx % d->nq].id;
        d->used_idx += 1;
        /* A non-zero status means the device failed the request.
         * Wake the waiter; virtio_disk_rw_multiple reports the
         * failure via d->info[id].status. */
        struct buf *b = d->info[id].b;
        b->disk = 0; // disk is done with buf
        thread_wakeup_chan(b);
    }

    release(&d->vdisk_lock);
  }
}
