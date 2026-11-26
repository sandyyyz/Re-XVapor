//
// virtio device definitions.
// the transport register surface (vt_*, arch.h) plus the shared
// virtqueue structures. only tested with qemu.
//
// the virtio spec:
// https://docs.oasis-open.org/virtio/virtio/v1.1/virtio-v1.1.pdf
//

/* ---- the transport register numbers (arch.h vt_* contract) ----
 * The disk driver speaks LEGACY virtqueue semantics (32-bit PFN
 * queue, no modern feature negotiation); each arch maps these onto
 * its transport: riscv drives virtio-mmio (register map below),
 * loongarch drives virtio-pci BAR0 legacy I/O (mapped in
 * arch/loongarch/pci.c). */
enum {
  VT_STATUS,          /* 8-bit: ACK/DRIVER/DRIVER_OK/FEATURES_OK */
  VT_HOST_FEATURES,  /* 32-bit RO */
  VT_GUEST_FEATURES, /* 32-bit WO */
  VT_GUEST_PAGESZ,   /* mmio-only: PFN units; no-op on pci (4K) */
  VT_QUEUE_SEL,      /* queue select */
  VT_QUEUE_NUM_MAX,  /* RO */
  VT_QUEUE_NUM,      /* WO */
  VT_QUEUE_PFN,      /* 32-bit: physical page of the queue */
  VT_QUEUE_NOTIFY,   /* WO: kick the queue */
};

// virtio mmio control registers (the RISCV transport map; qemu
// virtio_mmio.h). LEGACY (version 1): the queue registers are the
// pre-1.0 layout this driver speaks.
#define VIRTIO_MMIO_MAGIC_VALUE		0x000 // 0x74726976 ("virt")
#define VIRTIO_MMIO_VERSION		0x004 // 1 = LEGACY (this driver), 2 = modern
#define VIRTIO_MMIO_DEVICE_ID		0x008 // 2 = blk, 0 = none present
#define VIRTIO_MMIO_VENDOR_ID		0x00c // 0x554d4551 ("QEMU")
#define VIRTIO_MMIO_DEVICE_FEATURES	0x010
#define VIRTIO_MMIO_DRIVER_FEATURES	0x020
#define VIRTIO_MMIO_GUEST_PAGE_SIZE 0x028  // page size for PFN, write-only
#define VIRTIO_MMIO_QUEUE_SEL		0x030 // select queue, write-only
#define VIRTIO_MMIO_QUEUE_NUM_MAX	0x034 // max size of current queue, read-only
#define VIRTIO_MMIO_QUEUE_NUM		0x038 // size of current queue, write-only
#define VIRTIO_MMIO_QUEUE_PFN 0x040        // physical page number for queue, read/write
#define VIRTIO_MMIO_QUEUE_NOTIFY	0x050 // write-only
#define VIRTIO_MMIO_INTERRUPT_STATUS	0x060 // read-only
#define VIRTIO_MMIO_INTERRUPT_ACK	0x064 // write-only
#define VIRTIO_MMIO_STATUS		0x070 // read/write

// status register bits, from qemu virtio_config.h
#define VIRTIO_CONFIG_S_ACKNOWLEDGE	1
#define VIRTIO_CONFIG_S_DRIVER		2
#define VIRTIO_CONFIG_S_DRIVER_OK	4
#define VIRTIO_CONFIG_S_FEATURES_OK	8

// device feature bits
#define VIRTIO_BLK_F_RO              5	/* Disk is read-only */
#define VIRTIO_BLK_F_SCSI            7	/* Supports scsi command passthru */
#define VIRTIO_BLK_F_CONFIG_WCE     11	/* Writeback mode available in config */
#define VIRTIO_BLK_F_MQ             12	/* support more than one vq */
#define VIRTIO_F_ANY_LAYOUT         27
#define VIRTIO_RING_F_INDIRECT_DESC 28
#define VIRTIO_RING_F_EVENT_IDX     29


// this many virtio descriptors.
// must be a power of two.
#define NUM 32

// a single descriptor, from the spec.
struct virtq_desc {
  uint64 addr;
  uint32 len;
  uint16 flags;
  uint16 next;
};
#define VRING_DESC_F_NEXT  1 // chained with another descriptor
#define VRING_DESC_F_WRITE 2 // device writes (vs read)

// the (entire) avail ring, from the spec.
struct virtq_avail {
  uint16 flags; // always zero
  uint16 idx;   // driver will write ring[idx] next
  uint16 ring[NUM]; // descriptor numbers of chain heads
  uint16 unused;
};

// one entry in the "used" ring, with which the
// device tells the driver about completed requests.
struct virtq_used_elem {
  uint32 id;   // index of start of completed descriptor chain
  uint32 len;
};

struct virtq_used {
  uint16 flags; // always zero
  uint16 idx;   // device increments when it adds a ring[] entry
  struct virtq_used_elem ring[NUM];
};

// these are specific to virtio block devices, e.g. disks,
// described in Section 5.2 of the spec.

#define VIRTIO_BLK_T_IN  0 // read the disk
#define VIRTIO_BLK_T_OUT 1 // write the disk

// the format of the first descriptor in a disk request.
// to be followed by two more descriptors containing
// the block, and a one-byte status.
struct virtio_blk_req {
  uint32 type; // VIRTIO_BLK_T_IN or ..._OUT
  uint32 reserved;
  uint64 sector;
};


struct virtio_blk_config {
  uint64_t capacity; /* The capacity (in 512-byte sectors). */
  uint32_t size_max; /* The maximum segment size (if VIRTIO_BLK_F_SIZE_MAX) */
  uint32_t seg_max; /* The maximum number of segments (if VIRTIO_BLK_F_SEG_MAX) */

  /* Geometry of the device (if VIRTIO_BLK_F_GEOMETRY) */
  struct virtio_blk_geometry {
      uint16_t cylinders;
      uint8_t heads;
      uint8_t sectors;
  } geometry;

  uint32_t blk_size; /* Block size of device (if VIRTIO_BLK_F_BLK_SIZE) */

  struct virtio_blk_topology {
      /* # Of logical blocks per physical block (log2) */
      uint8_t physical_block_exp;
      /* Offset of first aligned logical block */
      uint8_t alignment_offset;
      /* Suggested minimum I/O size in blocks */
      uint16_t min_io_size;
      /* Optimal (suggested maximum) I/O size in blocks */
      uint32_t opt_io_size;
  } topology;

  uint8_t writeback;
  uint8_t unused0;
  uint16_t num_queues;
  uint32_t max_discard_sectors;
  uint32_t max_discard_seg;
  uint32_t discard_sector_alignment;
  uint32_t max_write_zeroes_sectors;
  uint32_t max_write_zeroes_seg;
  uint8_t write_zeroes_may_unmap;
  uint8_t unused1[3];
  uint32_t max_secure_erase_sectors;
  uint32_t max_secure_erase_seg;
  uint32_t secure_erase_sector_alignment;
} __attribute__((packed));

extern struct virtio_blk_config blk_cfg;