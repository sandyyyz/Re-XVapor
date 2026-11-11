// Physical memory allocator, for user processes,
// kernel stacks, page-table pages,
// and pipe buffers. Allocates whole 4096-byte pages.

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "riscv.h"
#include "defs.h"
#include "atomic.h"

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

void kinit() {
  initlock(&kmem.lock, "kmem");
  freerange(end, (void *)PHYSTOP);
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

  if (((uint64)pa % PGSIZE) != 0 || (char *)pa < end || (uint64)pa >= PHYSTOP)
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

/** 
 * @brief allocate one page of physical memory,
 * @attention just support size <= PAGESIZE right now
 */
void *kmalloc(uint size) {
  if(size > PGSIZE)
    return 0;
  void *p = kalloc();
  return p;
}

void  *kcalloc(int n, uint size) {
  if(n * size > PGSIZE)
    return 0;
  void *p = kalloc();
  return p;
}

uint64 freemem_pages() {
  return atomic_read(&g_freecnt);
}

uint64 freemem_bytes() {
  return atomic_read(&g_freecnt) * PGSIZE;
}

uint64 totalram_bytes() {
  return (PHYSTOP - (uint64)end);
}