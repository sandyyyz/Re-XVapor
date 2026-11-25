/* LoongArch bring-up memory layer (b10-4): free-list page allocator
 * over RAM bank0 behind the image, and the user page tables.
 *
 * LoongArch TLB refill is software: the walker format is ours, so the
 * tree mirrors the riscv side (sv39-style: three 512-entry levels,
 * 9+9+9+12 = 39-bit user VA) to keep the future generic vm layer
 * symmetric. PTE: V(0), W(1), U(2), PA in [55:10] -- the refill
 * walker copies the PA into TLBELO with V|D|PLV3|MAT=coherent.
 */
#include "types.h"
#include "loongarch.h"
#include "memlayout.h"

extern char end[];              /* first free byte of the kernel image */

/* the generic layer (string.c) is not linked into the bring-up yet */
static void
fill64(void *dst, uint64 v, uint64 n)
{
  volatile uint64 *d = dst;
  for(uint64 i = 0; i < n / 8; i++)
    d[i] = v;
}

static void
copy64(void *dst, const void *src, uint64 n)
{
  volatile uint64 *d = dst;
  const uint64 *s = src;
  for(uint64 i = 0; i < n / 8; i++)
    d[i] = s[i];
}

struct run {
  struct run *next;
};

static struct run *freelist;

void
kfree(void *pa)
{
  struct run *r;
  uint64 va = (uint64)pa;

  if(va != PGROUNDDOWN(va) || va < KERNEL_VA((uint64)end) ||
     va >= KERNEL_DMW1_VA + PHYSTOP)
    return;                     /* bring-up: leak instead of panic */
  r = (struct run *)va;
  fill64(r, 0, PGSIZE);
  r->next = freelist;
  freelist = r;
}

void *
kalloc(void)
{
  struct run *r = freelist;
  if(r) {
    freelist = r->next;
    fill64(r, 0, PGSIZE);
  }
  return r;
}

void
kinit(void)
{
  uint64 p = PGROUNDUP(KERNEL_VA((uint64)end));
  for(; p + PGSIZE <= KERNEL_DMW1_VA + PHYSTOP; p += PGSIZE)
    kfree((void *)p);
}

/* --- page tables --- */

#define PTE_V (1uL << 0)
#define PTE_W (1uL << 1)
#define PTE_U (1uL << 2)
#define PTE2PA(pte) ((pte) >> 10 << 12)
#define PA2PTE(pa) (((uint64)(pa) >> 12) << 10)
#define PXSHIFT(level) (12 + 9 * (level))
#define PX(level, va) (((va) >> PXSHIFT(level)) & 0x1ff)

/* 512 entries, one page per table */
uint64 *
uvmcreate(void)
{
  return kalloc();
}

/* return the leaf page's address (kernel-VA form) for va, or 0 */
uint64
walkaddr(uint64 *pt, uint64 va)
{
  for(int level = 2; level > 0; level--) {
    uint64 *pde = &pt[PX(level, va)];
    if(!(*pde & PTE_V))
      return 0;
    pt = (uint64 *)PTE2PA(*pde);
  }
  uint64 pte = pt[PX(0, va)];
  if(!(pte & PTE_V))
    return 0;
  return PTE2PA(pte);
}

/* map one user page (allocates intermediate tables) */
int
uvmmap(uint64 *pt, uint64 va, uint64 pa)
{
  for(int level = 2; level > 0; level--) {
    uint64 *pde = &pt[PX(level, va)];
    if(*pde & PTE_V) {
      pt = (uint64 *)PTE2PA(*pde);
    } else {
      uint64 *np = kalloc();
      if(!np)
        return -1;
      *pde = PA2PTE((uint64)np) | PTE_V;
      pt = np;
    }
  }
  uint64 *pte = &pt[PX(0, va)];
  if(*pte & PTE_V)
    return -1;                  /* remap: bring-up bug */
  *pte = PA2PTE(pa) | PTE_V | PTE_W | PTE_U;
  return 0;
}

/* free all user pages and intermediate tables of pt */
void
uvmfree(uint64 *pt)
{
  for(int i = 0; i < 512; i++) {
    uint64 pde = pt[i];
    if(pde & PTE_V) {
      uint64 *l1 = (uint64 *)PTE2PA(pde);
      for(int j = 0; j < 512; j++) {
        uint64 pme = l1[j];
        if(!(pme & PTE_V))
          continue;
        uint64 *l0 = (uint64 *)PTE2PA(pme);
        for(int k = 0; k < 512; k++)   /* leaf user pages */
          if(l0[k] & PTE_V)
            kfree((void *)PTE2PA(l0[k]));
        kfree(l0);                     /* then the L0 table itself */
      }
      kfree(l1);
    }
  }
  kfree(pt);
}

/* deep-copy address space `old` into a fresh pagetable (eager, no COW) */
uint64 *
uvmcopy(uint64 *old)
{
  uint64 *pt = uvmcreate();
  if(!pt)
    return 0;
  for(int i = 0; i < 512; i++) {
    uint64 pde = old[i];
    if(!(pde & PTE_V))
      continue;
    uint64 *l1 = (uint64 *)PTE2PA(pde);
    for(int j = 0; j < 512; j++) {
      uint64 pme = l1[j];
      if(!(pme & PTE_V))
        continue;
      uint64 *l0 = (uint64 *)PTE2PA(pme);
      for(int k = 0; k < 512; k++) {
        uint64 pte = l0[k];
        if(!(pte & PTE_V))
          continue;
        uint64 va = ((uint64)i << 30) | ((uint64)j << 21) | ((uint64)k << 12);
        void *np = kalloc();
        if(!np || uvmmap(pt, va, (uint64)np) < 0) {
          kfree(np);
          uvmfree(pt);
          return 0;
        }
        copy64(np, (void *)PTE2PA(pte), PGSIZE);
      }
    }
  }
  return pt;
}
