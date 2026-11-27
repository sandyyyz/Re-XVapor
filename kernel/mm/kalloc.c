// Physical memory allocator, for user processes,
// kernel stacks, page-table pages,
// and pipe buffers. Allocates whole 4096-byte pages.

#include "types.h"
#include "param.h"
#include "spinlock.h"
#include "arch.h"
#include "defs.h"
#include "atomic.h"
#include "proc.h"

atomic_t g_freecnt = ATOMIC_INIT(0);

void freerange(void *pa_start, void *pa_end);

extern char end[]; // first address after kernel.
                   // defined by kernel.ld.

struct run {
  struct run *next;
};

struct {
  struct spinlock lock;
  struct run *freelist;
} kmem;

/* ------------------------------------------------------------------ */
/* Slab allocator for small kernel objects.                            */
/*                                                                    */
/* kmalloc()/kcalloc() requests up to SLAB_MAX bytes are served from  */
/* per-size-class slab caches (one freelist per class, objects carved */
/* out of whole pages taken from the page allocator). Each object is */
/* preceded by a 16-byte header (magic + cache id + in-use bit) so    */
/* that kfree() can tell a slab object from a page pointer and detect */
/* double frees. Larger requests (up to PGSIZE) still get a whole    */
/* page, exactly like before. Requests larger than a page fail loudly */
/* (error message) instead of silently returning NULL.                */
/* ------------------------------------------------------------------ */

#define SLAB_HDR_MAGIC 0x514b4d41 /* "QKMA" */
#define SLAB_HDR_SZ    16
#define SLAB_NCLASS    6

/* object payload sizes per class */
static const uint32 slab_class_size[SLAB_NCLASS] = {16, 32, 64, 128, 256, 512};
#define SLAB_MAX slab_class_size[SLAB_NCLASS - 1]

struct slab_hdr {
  uint32 magic;
  uint16 cache_id;
  uint16 inuse;
};

struct slab_cache {
  struct spinlock lock;
  void *free_list;  /* free objects, linked through their payload */
  uint32 stride;    /* header + payload */
};

static struct slab_cache slab_caches[SLAB_NCLASS];

void slab_init(void) {
  for (int i = 0; i < SLAB_NCLASS; i++) {
    initlock(&slab_caches[i].lock, "slab");
    slab_caches[i].free_list = 0;
    slab_caches[i].stride = slab_class_size[i] + SLAB_HDR_SZ;
  }
}

static inline void *
obj_slab_payload(char *obj)
{
  return obj + SLAB_HDR_SZ;
}

/* Carve one fresh slab page into objects and push them all onto the
 * cache freelist. Returns one object for the caller (held out of the
 * freelist) or 0 if the page allocator is exhausted. */
static void *
slab_grow(struct slab_cache *c, uint16 cache_id)
{
  char *page = kalloc();
  if (!page)
    return 0;

  /* number of objects that fit in one page */
  uint32 n = PGSIZE / c->stride;

  /* build the freelist back-to-front so the first object is at the
   * lowest address (order is cosmetic) */
  void *list = 0;
  for (uint32 i = 0; i < n; i++) {
    char *obj = page + i * c->stride;
    struct slab_hdr *h = (struct slab_hdr *)obj;
    h->magic = SLAB_HDR_MAGIC;
    h->cache_id = cache_id;
    h->inuse = 0;
    *(void **)obj_slab_payload(obj) = list;
    list = obj;
  }
  c->free_list = list;
  return list; /* hand out the head; remove it below */
}

static void *
slab_alloc(struct slab_cache *c, uint16 cache_id)
{
  acquire(&c->lock);
  if (!c->free_list) {
    void *obj = slab_grow(c, cache_id);
    if (!obj) {
      release(&c->lock);
      return 0;
    }
    /* slab_grow returned the head object; take it out of the list */
    c->free_list = *(void **)obj_slab_payload(obj);
    struct slab_hdr *h = (struct slab_hdr *)obj;
    h->inuse = 1;
    release(&c->lock);
    return obj_slab_payload(obj);
  }
  void *obj = c->free_list;
  c->free_list = *(void **)obj_slab_payload(obj);
  struct slab_hdr *h = (struct slab_hdr *)obj;
  h->inuse = 1;
  release(&c->lock);
  /* recycled objects carry stale data; kmalloc/kcalloc promise
   * zeroed memory (callers rely on it, e.g. lwext4 ext4_calloc) */
  memset(obj_slab_payload(obj), 0, c->stride - SLAB_HDR_SZ);
  return obj_slab_payload(obj);
}

static void
slab_free(struct slab_cache *c, struct slab_hdr *h)
{
  char *obj = (char *)h;
  if (h->magic != SLAB_HDR_MAGIC)
    panic("slab_free: bad magic");
  if (!h->inuse)
    panic("slab_free: double free");
  acquire(&c->lock);
  h->inuse = 0;
  *(void **)obj_slab_payload(obj) = c->free_list;
  c->free_list = obj;
  release(&c->lock);
}

/* Does ptr look like an object owned by a slab cache? */
static struct slab_hdr *
slab_obj_hdr(void *ptr)
{
  if ((uint64)ptr % PGSIZE == 0)
    return 0; /* page-aligned: a page pointer, not a slab object */
  struct slab_hdr *h = (struct slab_hdr *)((char *)ptr - SLAB_HDR_SZ);
  if (h->magic != SLAB_HDR_MAGIC || h->cache_id >= SLAB_NCLASS)
    return 0;
  return h;
}

void *
kmalloc_slab(uint size)
{
  if (size == 0 || size > SLAB_MAX)
    return 0;
  for (int i = 0; i < SLAB_NCLASS; i++) {
    if (size <= slab_class_size[i])
      return slab_alloc(&slab_caches[i], i);
  }
  return 0;
}

/* Boot-time self test for the slab caches: allocate / pattern /
 * free / re-allocate across every size class and verify the
 * zeroing contract. Runs on every boot; silent unless it fails.
 * The double-free and bad-magic panics are exercised only by
 * code review (they are unrecoverable). */
static void
slab_selftest(void)
{
  for (int i = 0; i < SLAB_NCLASS; i++) {
    uint32 sz = slab_class_size[i];
    char *a, *b, *c;
    a = kmalloc_slab(sz);
    b = kmalloc_slab(sz);
    c = kmalloc_slab(sz);
    if (!a || !b || !c)
      panic("slab selftest: alloc failed");
    for (uint32 j = 0; j < sz; j++) {
      a[j] = (char)(j & 0xff);
      b[j] = (char)((j + 1) & 0xff);
    }
    kfree(a);
    kfree(b);
    kfree(c);
    /* re-allocate: memory must come back zeroed */
    a = kmalloc_slab(sz);
    for (uint32 j = 0; j < sz; j++)
      if (a[j] != 0)
        panic("slab selftest: recycled object not zeroed");
    kfree(a);
  }
  /* page path still works alongside slabs */
  {
    char *pg = kmalloc(2048);
    if (!pg || (uint64)pg % PGSIZE != 0)
      panic("slab selftest: page path broken");
    kfree(pg);
  }
}

void kinit() {
  initlock(&kmem.lock, "kmem");
  slab_init();
  freerange(end, (void *)PHYSTOP);
  /* extra arch banks (loongarch's high RAM above the 256M low
   * window); same space as end/PHYSTOP, so plain freerange works */
  for(int i = 0;; i++) {
    uint64 bs, be;
    if(!arch_ram_bank(i, &bs, &be))
      break;
    freerange((void *)bs, (void *)be);
  }
  slab_selftest();

  /* one boot line: how many pages the allocator owns. Serves the
   * memory-bank work: loongarch -m 1G should show ~64k (low bank
   * above the kernel image) + ~196k (the 768M high bank) pages */
  {
    uint64 n = 0;
    struct run *r;
    acquire(&kmem.lock);
    for(r = kmem.freelist; r; r = r->next)
      n++;
    release(&kmem.lock);
    printf("kinit: %d pages (%d MB) free\n", (int)n,
           (int)(n * PGSIZE / (1024 * 1024)));
  }
}

void freerange(void *pa_start, void *pa_end) {
  char *p;
  p = (char *)PGROUNDUP((uint64)pa_start);
  for (; p + PGSIZE <= (char *)pa_end; p += PGSIZE)
    kfree(p);
}
// junk == 1
// add to freelist
// Free the page of physical memory pointed at by pa,
// which normally should have been returned by a
// call to kalloc().  (The exception is when
// initializing the allocator; see kinit above.)
void kfree(void *pa) {
  struct run *r;

  /* slab objects carry a header; pages are page-aligned */
  struct slab_hdr *sh = slab_obj_hdr(pa);
  if (sh) {
    slab_free(&slab_caches[sh->cache_id], sh);
    return;
  }

  /* the page must come from a range kinit freed: [end, PHYSTOP)
   * or one of the arch's extra RAM banks (loongarch's high RAM) */
  int ok = ((uint64)pa % PGSIZE) == 0 && (char *)pa >= end &&
           (uint64)pa < (uint64)PHYSTOP;
  if(!ok)
    for(int i = 0;; i++) {
      uint64 bs, be;
      if(!arch_ram_bank(i, &bs, &be))
        break;
      if((uint64)pa >= bs && (uint64)pa < be) {
        ok = 1;
        break;
      }
    }
  if(!ok)
    panic("kfree");

  // Fill with junk to catch dangling refs.
  memset(pa, 1, PGSIZE);

  r = (struct run *)pa;

  acquire(&kmem.lock);
  // 头插
  r->next = kmem.freelist;
  kmem.freelist = r;
  release(&kmem.lock);

  atomic_fetch_inc(&g_freecnt);
}

// 1. 尝试从freelist中取
// 2. fill with junk == 5
// Allocate one 4096-byte page of physical memory.
// Returns a pointer that the kernel can use.
// Returns 0 if the memory cannot be allocated.
void *kalloc(void) {
  struct run *r;

  acquire(&kmem.lock);
  r = kmem.freelist;
  if (r)
    kmem.freelist = r->next;
  release(&kmem.lock);

  if (r) {
    memset((char *)r, 0, PGSIZE); // fill with junk
    atomic_fetch_dec(&g_freecnt);
  }
  return (void *)r;
}

/// @brief allocate one page of physical memory and fill with 0
/// @param  
/// @return physical address
void *kzalloc(void) {
  /* kalloc already zeroes the page it hands out -- this used to be
   * a verbatim copy of kalloc's body (pop, memset 0), which also
   * silently bypassed every diagnostic layered into kalloc's pop
   * path (the b24-session freelist bitmap never saw kzalloc pages,
   * making every later free of one look like a double free) */
  return kalloc();
}

/** 
 * @brief allocate one page of physical memory,
 * @attention just support size <= PAGESIZE right now
 */
void *kmalloc(uint size) {
  if (size == 0)
    return 0;
  if (size > PGSIZE) {
    /* fail loudly: silent NULL has hidden OOM bugs before */
    printf("kmalloc: %d bytes exceeds one page\n", size);
    return 0;
  }
  if (size <= SLAB_MAX)
    return kmalloc_slab(size);
  void *p = kalloc();
  return p;
}

void  *kcalloc(int n, uint size) {
  if (n < 0 || size == 0)
    return 0;
  uint64_t total = (uint64_t)n * size;
  if (total > PGSIZE) {
    printf("kcalloc: %d x %d bytes exceeds one page\n", n, size);
    return 0;
  }
  if (total == 0)
    return 0;
  if (total <= SLAB_MAX)
    return kmalloc_slab(total); /* slab objects are zeroed by kalloc */
  void *p = kalloc();
  return p;
}



uint64 freemem_bytes() {
  return atomic_read(&g_freecnt) * PGSIZE;
}

uint64 totalram_bytes() {
  return (PHYSTOP - (uint64)end);
}