//
// driver for qemu's virtio disk device (virtio 1.0, MMIO).
// synchronous writes, batched requests (see backlog-3).
//

//
// driver for qemu's virtio disk device.
// uses qemu's mmio interface to virtio.
//
// qemu ... -drive file=fs.img,if=none,format=raw,id=x0 -device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0
//

#include "types.h"
#include "debug.h"
#include "arch.h"
#include "defs.h"
#include "param.h"
#include "spinlock.h"
#include "virtio.h"
#include "buf.h"

// the address of virtio mmio register r.
#define R(r) ((volatile uint32 *)(VIRTIO0 + (r)))

static struct disk
{
    char pages[2 * PGSIZE];

    // a set (not a ring) of DMA descriptors, with which the
    // driver tells the device where to read and write individual
    // disk operations. there are NUM descriptors.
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
    // there are NUM used ring entries.
    struct virtq_used *used;

    // our own book-keeping.
    char free[NUM];  // is a descriptor free?
    uint16 used_idx; // we've looked this far in used[2..NUM].

    // track info about in-flight operations,
    // for use when completion interrupt arrives.
    // indexed by first descriptor index of chain.
    struct
    {
        struct buf *b;
        char status;
    } info[NUM];

    // disk command headers.
    // one-for-one with descriptors, for convenience.
    struct virtio_blk_req ops[NUM];

    struct spinlock vdisk_lock;

} __attribute__((aligned(PGSIZE))) disk;

/* set by virtio_disk_init when the MMIO probe finds no device (e.g.
 * the loongarch board until its block-device batch): every rw then
 * fails fast instead of waiting for an interrupt that never comes */
static int disk_present = 0;

void virtio_disk_init(void)
{
    uint32 status = 0;

    initlock(&disk.vdisk_lock, "virtio_disk");

    /* arch gate before touching any config: on QEMU loongarch an
     * empty platform-bus slot REJECTS reads (ADEM), so the arch
     * decides whether probing is even possible (arch.h). */
    if(!arch_virtio_disk_expected()) {
        Warn("virtio disk not expected on this board -- no root fs");
        disk_present = 0;
        return;
    }

    /* probe before touching any config: unassigned MMIO reads 0, so
     * without this the queue setup below panics ("no queue 0") and
     * a rw on the ghost device would sleep forever. Tolerate absence
     * (boot without a root fs) instead.
     * Version must be 1 (LEGACY virtio-mmio): the register layout
     * this driver speaks below (QueueNum@0x30, QueuePFN@0x40, ...)
     * IS the legacy layout, and QEMU riscv/loongarch expose legacy
     * devices. Version 2 (modern) moved every register -- a v2
     * device must be rejected, not driven with legacy offsets. */
    if(*R(VIRTIO_MMIO_MAGIC_VALUE) != 0x74726976 ||
       *R(VIRTIO_MMIO_VERSION) != 1 ||
       *R(VIRTIO_MMIO_DEVICE_ID) != 2 ||
       *R(VIRTIO_MMIO_VENDOR_ID) != 0x554d4551){
        Warn("virtio disk not present at %p -- no root fs", VIRTIO0);
        disk_present = 0;
        return;
    }
    disk_present = 1;

    // set ACKNOWLEDGE status bit
    status |= VIRTIO_CONFIG_S_ACKNOWLEDGE;
    *R(VIRTIO_MMIO_STATUS) = status;

    // set DRIVER status bit
    status |= VIRTIO_CONFIG_S_DRIVER;
    *R(VIRTIO_MMIO_STATUS) = status;

    // negotiate features
    uint64 features = *R(VIRTIO_MMIO_DEVICE_FEATURES);
    features &= ~(1 << VIRTIO_BLK_F_RO);
    features &= ~(1 << VIRTIO_BLK_F_SCSI);
    features &= ~(1 << VIRTIO_BLK_F_CONFIG_WCE);
    features &= ~(1 << VIRTIO_BLK_F_MQ);
    features &= ~(1 << VIRTIO_F_ANY_LAYOUT);
    features &= ~(1 << VIRTIO_RING_F_EVENT_IDX);
    features &= ~(1 << VIRTIO_RING_F_INDIRECT_DESC);
    *R(VIRTIO_MMIO_DRIVER_FEATURES) = features;

    // tell device that feature negotiation is complete.
    status |= VIRTIO_CONFIG_S_FEATURES_OK;
    *R(VIRTIO_MMIO_STATUS) = status;

    // re-read status to ensure FEATURES_OK is set.
    // status = *R(VIRTIO_MMIO_STATUS);
    // if(!(status & VIRTIO_CONFIG_S_FEATURES_OK))
    //   panic("virtio disk FEATURES_OK unset");

    // tell device we're completely ready.
    status |= VIRTIO_CONFIG_S_DRIVER_OK;
    *R(VIRTIO_MMIO_STATUS) = status;

    *R(VIRTIO_MMIO_GUEST_PAGE_SIZE) = PGSIZE;

    // initialize queue 0.
    *R(VIRTIO_MMIO_QUEUE_SEL) = 0;

    // ensure queue 0 is not in use.
    // if(*R(VIRTIO_MMIO_QUEUE_READY))
    //   panic("virtio disk should not be ready");

    // check maximum queue size.
    uint32 max = *R(VIRTIO_MMIO_QUEUE_NUM_MAX);
    if (max == 0)
        panic("virtio disk has no queue 0");
    if (max < NUM)
        panic("virtio disk max queue too short");

    // allocate and zero queue memory.
    // disk.desc = kalloc();
    // disk.avail = kalloc();
    // disk.used = kalloc();
    // if(!disk.desc || !disk.avail || !disk.used)
    //   panic("virtio disk kalloc");
    // memset(disk.desc, 0, PGSIZE);
    // memset(disk.avail, 0, PGSIZE);
    // memset(disk.used, 0, PGSIZE);

    // set queue size.
    *R(VIRTIO_MMIO_QUEUE_NUM) = NUM;
    memset(disk.pages, 0, sizeof(disk.pages));
    /* legacy QUEUE_PFN is the PHYSICAL frame number of the queue:
     * on loongarch the kernel VA carries the DMW tag and must be
     * translated (arch.h contract; riscv happens to be identity) */
    *R(VIRTIO_MMIO_QUEUE_PFN) = arch_kva_to_pa(disk.pages) >> PGSHIFT;

    // write physical addresses.
    // *R(VIRTIO_MMIO_QUEUE_DESC_LOW) = (uint64)disk.desc;
    // *R(VIRTIO_MMIO_QUEUE_DESC_HIGH) = (uint64)disk.desc >> 32;
    // *R(VIRTIO_MMIO_DRIVER_DESC_LOW) = (uint64)disk.avail;
    // *R(VIRTIO_MMIO_DRIVER_DESC_HIGH) = (uint64)disk.avail >> 32;
    // *R(VIRTIO_MMIO_DEVICE_DESC_LOW) = (uint64)disk.used;
    // *R(VIRTIO_MMIO_DEVICE_DESC_HIGH) = (uint64)disk.used >> 32;

    // queue is ready.
    // *R(VIRTIO_MMIO_QUEUE_READY) = 0x1;
    disk.desc = (struct virtq_desc *)disk.pages;
    disk.avail = (struct virtq_avail *)(disk.pages + NUM * sizeof(struct virtq_desc));
    disk.used = (struct virtq_used *)(disk.pages + PGSIZE);

    // all NUM descriptors start out unused.
    for (int i = 0; i < NUM; i++)
        disk.free[i] = 1;

    // tell device we're completely ready.
    // status |= VIRTIO_CONFIG_S_DRIVER_OK;
    // *R(VIRTIO_MMIO_STATUS) = status;

    // plic.c and trap.c arrange for interrupts from VIRTIO0_IRQ.
}

// find a free descriptor, mark it non-free, return its index.
static int
alloc_desc()
{
    for (int i = 0; i < NUM; i++)
    {
        if (disk.free[i])
        {
            disk.free[i] = 0;
            return i;
        }
    }
    return -1;
}

// mark a descriptor as free.
static void
free_desc(int i)
{
    if (i >= NUM)
        panic("free_desc 1");
    if (disk.free[i])
        panic("free_desc 2");
    disk.desc[i].addr = 0;
    disk.desc[i].len = 0;
    disk.desc[i].flags = 0;
    disk.desc[i].next = 0;
    disk.free[i] = 1;
    thread_wakeup_chan(&disk.free[0]);
}

// free a chain of descriptors.
static void
free_chain(int i)
{
    while (1)
    {
        int flag = disk.desc[i].flags;
        int nxt = disk.desc[i].next;
        free_desc(i);
        if (flag & VRING_DESC_F_NEXT)
            i = nxt;
        else
            break;
    }
}

// allocate three descriptors (they need not be contiguous).
// disk transfers always use three descriptors.
static int
alloc_descs(int *restrict idx, int n)
{
    for (int i = 0; i < n; i++)
    {
        idx[i] = alloc_desc();
        if (idx[i] < 0)
        {
            for (int j = 0; j < i; j++)
                free_desc(idx[j]);
            return -1;
        }
    }
    return 0;
}

static int
virtio_disk_rw_multiple(struct buf *restrict bufs[], int nbuf, int write)
{
    // uint64 sector = b->blockno * (BSIZE / 512);
    int ndesc = nbuf + 2;
    if (ndesc > NUM)
        return -1;
    if (!disk_present)
        return -1; /* no device: fail fast, callers turn this into EIO */

    /* A single virtio request covers nbuf * 512 bytes starting at
     * one sector, so the buffers must map consecutive block
     * numbers. Silently accepting non-consecutive buffers would
     * write every buffer's data to the first buffer's sector. */
    for (int i = 1; i < nbuf; i++)
        if (bufs[i]->blockno != bufs[0]->blockno + i)
            return -1;

    acquire(&disk.vdisk_lock);

    // the spec's Section 5.2 says that legacy block operations use
    // three descriptors: one for type/reserved/sector, one for the
    // data, one for a 1-byte status result.

    // allocate the three descriptors.
    int idx[NUM];
    while (1)
    {
        if (alloc_descs(idx, ndesc) == 0)
            break;
        /* Descriptors exhausted: in-flight I/O completions (handled in
         * virtio_disk_intr) free their chains and wake us. Dropping
         * the request here silently lost writes. */
        thread_sleep(&disk.free[0], &disk.vdisk_lock, 0);
    }

    // format the three descriptors.
    // qemu's virtio-blk.c reads them.

    struct virtio_blk_req *buf0 = &disk.ops[idx[0]];
    struct virtq_desc *desc;

// if(write)
    //   buf0->type = VIRTIO_BLK_T_OUT; // write the disk
    // else
    //   buf0->type = VIRTIO_BLK_T_IN; // read the disk
    buf0->type = write ? VIRTIO_BLK_T_OUT : // write the disk
                         VIRTIO_BLK_T_IN;       // read the disk
    buf0->sector = bufs[0]->blockno * (BSIZE / 512);

    // first
    desc = &disk.desc[idx[0]];
    desc->addr = arch_kva_to_pa(buf0);
    desc->len = sizeof(struct virtio_blk_req);
    desc->flags = VRING_DESC_F_NEXT;
    desc->next = idx[1];

    for (int i = 1; i <= nbuf; i++)
    {
        desc = &disk.desc[idx[i]];
        desc->addr = arch_kva_to_pa(bufs[i - 1]->data);
        desc->len = BSIZE;
        desc->flags = write ? 0 :             // device reads b->data
                              VRING_DESC_F_WRITE; // device writes b->data
        desc->flags |= VRING_DESC_F_NEXT;
        desc->next = idx[i + 1];
    }

    // last
    desc = &disk.desc[idx[ndesc - 1]];
    desc->addr = arch_kva_to_pa(&disk.info[idx[0]].status);
    desc->len = 1;
    desc->flags = VRING_DESC_F_WRITE; // device writes the status
    desc->next = 0;

    /* Record struct buf for virtio_disk_intr(), which clears
     * b->disk and wakes us when the device reports completion. */
    disk.info[idx[0]].status = 0xff; // device writes 0 on success
    disk.info[idx[0]].b = bufs[0];
    bufs[0]->disk = 1; /* must be set before notify: the completion
                       * interrupt may arrive before we sleep */

    // tell the device the first index in our chain of descriptors.
    disk.avail->ring[disk.avail->idx % NUM] = idx[0];

    __sync_synchronize();

    // tell the device another avail ring entry is available.
    disk.avail->idx += 1; // not % NUM ...

    __sync_synchronize();

    *R(VIRTIO_MMIO_QUEUE_NOTIFY) = 0; // value is queue number

    // Wait for virtio_disk_intr() to say request has finished.
    // Writes must be synchronous as well: bio's bwrite ignores errors,
    // and returning before completion let later reads race the write
    // (and the old async path relied on the interrupt to free the
    // chain, which starved when NUM descriptors ran out).
    while (bufs[0]->disk == 1)
        thread_sleep(bufs[0], &disk.vdisk_lock, 0);

    int res = -(disk.info[idx[0]].status != 0);
    free_chain(idx[0]);

    release(&disk.vdisk_lock);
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

void virtio_disk_intr()
{
    acquire(&disk.vdisk_lock);

    // the device won't raise another interrupt until we tell it
    // we've seen this interrupt, which the following line does.
    // this may race with the device writing new entries to
    // the "used" ring, in which case we may process the new
    // completion entries in this interrupt, and have nothing to do
    // in the next interrupt, which is harmless.
    *R(VIRTIO_MMIO_INTERRUPT_ACK) = *R(VIRTIO_MMIO_INTERRUPT_STATUS) & 0x3;

    __sync_synchronize();

    // the device increments disk.used->idx when it
    // adds an entry to the used ring.

    while (disk.used_idx != disk.used->idx)
    {
        __sync_synchronize();
        int id = disk.used->ring[disk.used_idx % NUM].id;
        disk.used_idx += 1;
        /* A non-zero status means the device failed the request.
         * Wake the waiter; virtio_disk_rw_multiple reports the
         * failure via disk.info[id].status. */
        struct buf *b = disk.info[id].b;
        b->disk = 0; // disk is done with buf
        thread_wakeup_chan(b);
    }

    release(&disk.vdisk_lock);
}
