/* LoongArch memory layer: the user page tables implementing the
 * arch-neutral interface of include/vm.h (b10-5b). The page
 * allocator itself is the generic mm/kalloc.c (b10-6): its free
 * range [end, PHYSTOP) is entirely DMW1-tagged kernel VAs here, so
 * pages round-trip through PA2PTE/PTE2PA with the tag preserved.
 *
 * LoongArch TLB refill is software: the walker format is ours; the
 * tree mirrors the riscv geometry (sv39-style: three 512-entry
 * levels, 9+9+9+12 = 39-bit user VA). PTE flag bits are this
 * port's own layout (V(0), W(1), U(2) -- see arch/loongarch.h),
 * PA in [55:10]; the refill walker copies the PA into TLBELO with
 * V|D|PLV3|MAT=coherent.
 *
 * The kernel itself runs in the DMW window: kvminit/kvminithart/
 * kvmmap are no-ops (there is no kernel page table).
 *
 * TLB staleness: address-space switches invtlb-all in the trap
 * layer (usertrapret) instead of per-address-space ASIDs; the
 * walker below still fills under whatever the ASID CSR holds
 * (b10-6; per-ASID entries return with SMP).
 */
#include "types.h"
#include "arch/loongarch.h"
#include "memlayout.h"
#include "vm.h"
#include "proc.h"
#include "defs.h"

extern char end[];              /* first free byte of the kernel image */

void invtlb_all(void);         /* trap.c */
void invtlb_va(uint64 va);     /* trap.c */

/* TLBELO (cpu-csr.h TLBENTRY_64): V|D|PLV=3|MAT=coherent, PPN at
 * [47:12]. G=0: entries match only the current ASID. */
#define TLBELO(pa) (((uint64)(pa) & 0xfffffffff000UL) | 0x1fUL)

/* vectors.S's dedicated refill stack (tlbrefill_vec saves the
 * interrupted state here before calling tlb_fill) */
/* PER-CPU (b16): the refill vector saves the interrupted
 * psABI-clobbered registers here and runs the C walker on it -- a
 * single 288-byte area had both cpus' refills overwriting each
 * other's saved registers (random ra/fp garbage, crashes all over
 * the map). 512 bytes per cpu keeps the *512 indexing in the
 * vector's early window shift-only. */
char refill_stack[NCPU][512] __attribute__((aligned(16)));

/* the software refill walker: fill the 4K odd/even pair around
 * badv from the current process's page table. An unmapped half is
 * filled V=0, which converts a retry into a PIL/PIS/PIF fault at
 * EENTRY, never a refill loop. */
void
tlb_fill(uint64 badv)
{
  uint64 base = badv & ~0x1fffUL;
  uint64 e0 = 0, e1 = 0;
  struct proc *p = myproc();

  if(p && p->mm->pagetable) {
    uint64 pa = walkaddr(p->mm->pagetable, base);
    if(pa)
      e0 = TLBELO(pa);
    pa = walkaddr(p->mm->pagetable, base + 0x1000);
    if(pa)
      e1 = TLBELO(pa);
  }
  csr_write(LOONGARCH_CSR_TLBRELO0, e0);
  csr_write(LOONGARCH_CSR_TLBRELO1, e1);
  /* hardware preloads only TLBREHI.VPPN; the PS field (log2 page
   * size, 12 for 4K) is ours to set (QEMU fill_tlb_entry) */
  uint64 hi = csr_read(LOONGARCH_CSR_TLBREHI);
  csr_write(LOONGARCH_CSR_TLBREHI, (hi & ~0x3fUL) | 12);
  __asm__ volatile("tlbfill");
}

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

/* byte-wise copy for unaligned/odd-length uaccess */
static void
copybytes(void *dst, const void *src, uint64 n)
{
  volatile char *d = dst;
  const char *s = src;
  for(uint64 i = 0; i < n; i++)
    d[i] = s[i];
}

/* the page allocator moved to the generic mm/kalloc.c (b10-6):
 * it frees [end, PHYSTOP) -- both DMW1-tagged kernel VAs on this
 * arch, so every kalloc() page round-trips through PTE2PA/PA2PTE
 * with the tag preserved (the TLB walker masks it into TLBELO) */

/* --- page tables --- */
/* PTE format/geometry macros come from arch/loongarch.h (PTE_V/W/U
 * at bits 0/1/2, PA in the high bits; PA2PTE/PTE2PA/PX round-trip) */

/* 512 entries, one page per table */
uint64 *
uvmcreate(void)
{
  return kalloc();
}

/* kernel-mapping ops: the kernel runs in the DMW window (no kernel
 * page table), so these are no-ops satisfying the vm.h interface */
void
kvminit(void)
{
}

void
kvminithart(void)
{
}

void
kvmmap(pagetable_t kpgtbl, uint64 va, uint64 pa, uint64 sz, int perm)
{
  (void)kpgtbl; (void)va; (void)pa; (void)sz; (void)perm;
}

/* return the PTE slot for va, allocating intermediate tables when
 * alloc != 0 (mirrors the riscv walk: same PX/PTE_V/PA2PTE macros) */
uint64 *
walk(pagetable_t pt, uint64 va, int alloc)
{
  for(int level = 2; level > 0; level--) {
    uint64 *pde = &pt[PX(level, va)];
    if(*pde & PTE_V) {
      pt = (uint64 *)PTE2PA(*pde);
    } else {
      /* short-circuit BEFORE kalloc (riscv's walk order): a
       * probe walk (alloc == 0) must not take a page off the
       * freelist. The old unconditional kalloc leaked one page per
       * hole-page probe -- invisible with compact low-base images,
       * but a sparse 4.9GB [0, sz) walk (uvmcopy/uvmunmap after a
       * default-base exec) burned the whole freelist (b12) */
      if(!alloc)
        return 0;
      uint64 *np = kalloc();
      if(!np)
        return 0;
      *pde = PA2PTE((uint64)np) | PTE_V;
      pt = np;
    }
  }
  return &pt[PX(0, va)];
}

/* return the leaf page's address (kernel-VA form) for va, or 0 */
uint64
walkaddr(pagetable_t pt, uint64 va)
{
  uint64 *pte = walk(pt, va, 0);
  if(!pte || !(*pte & PTE_V) || !(*pte & PTE_U))
    return 0;
  return PTE2PA(*pte);
}

/* map [va, va+size) -> pa.. with perm (the vm.h interface; the old
 * single-page uvmmap(pt, va, pa) became this) */
int
mappages(pagetable_t pt, uint64 va, uint64 size, uint64 pa, int perm)
{
  uint64 a = PGROUNDDOWN(va);
  uint64 last = PGROUNDDOWN(va + size - 1);
  for(;;) {
    uint64 *pte = walk(pt, a, 1);
    if(!pte)
      return -1;
    if(*pte & PTE_V)
      return -1;                /* remap: bring-up bug */
    *pte = PA2PTE(pa) | perm | PTE_V;
    if(a == last)
      break;
    a += PGSIZE;
    pa += PGSIZE;
  }
  /* the software refill caches misses as V=0 STLB entries: a page
   * mapped AFTER such a miss (brk growth over a stack-adjacent
   * refill's odd half, mmap, ...) would keep hitting the stale
   * V=0 entry -- PIS/PIL directly, with no new refill (hardware
   * walkers like riscv's never cache negatives). Drop the whole
   * TLB after any new user mapping. */
  if(perm & PTE_U)
    invtlb_all();
  return 0;
}

/* probe va's leaf PTE for a [0, sz) walker: when the mapping (or an
 * intermediate table) is absent, return 0 and set *span to the
 * bytes the absent level covers (1GB for a missing level-2 entry,
 * 2MB for a missing level-1 entry), so whole-gap skipping turns a
 * 4.9GB sparse-image walk from ~1.2M walks into a handful */
static uint64 *
walk_span(pagetable_t pt, uint64 va, uint64 *span)
{
  for(int level = 2; level > 0; level--) {
    uint64 *pde = &pt[PX(level, va)];
    if(!(*pde & PTE_V)) {
      *span = 1UL << PXSHIFT(level);
      return 0;
    }
    pt = (pagetable_t)PTE2PA(*pde);
  }
  *span = PGSIZE;
  return &pt[PX(0, va)];
}

/* remove npages of mappings from va (page-aligned); optionally free
 * the leaf pages. Every dropped leaf also drops its TLB entry
 * (invtlb_va): the file comment's "the switch to another address
 * space flushes" is NOT enough -- an unmap inside one address space
 * must take effect before the next ertn, or a stale entry keeps
 * answering the VA (user writes landing on freed freelist pages;
 * see invtlb_va). Sparse [0, sz) ranges skip whole absent spans
 * (walk_span). */
void
uvmunmap(pagetable_t pt, uint64 va, uint64 npages, int do_free)
{
  uint64 end = va + npages * PGSIZE;
  for(uint64 a = va; a < end; ) {
    uint64 span;
    uint64 *pte = walk_span(pt, a, &span);
    if(a + span > end)
      span = end - a;           /* clip the last span */
    if(!pte || !(*pte & PTE_V)) {
      a += span;                /* absent span: skip whole */
      continue;
    }
    if(do_free)
      kfree((void *)PTE2PA(*pte));
    *pte = 0;
    invtlb_va(a);
    a += PGSIZE;
  }
}

/* load the first user image at va 0 (one page per PGSIZE chunk) */
void
uvmfirst(pagetable_t pt, uchar *src, uint sz)
{
  for(uint64 i = 0; i < sz; i += PGSIZE) {
    char *mem = kalloc();
    if(!mem)
      return;                   /* bring-up: caller checks nothing */
    fill64(mem, 0, PGSIZE);
    if(mappages(pt, i, PGSIZE, (uint64)mem, PTE_W | PTE_U) < 0) {
      kfree(mem);
      return;
    }
    uint64 n = PGSIZE < sz - i ? PGSIZE : sz - i;
    copy64(mem, src + i, n);
  }
}

/* grow the address space from oldsz to newsz */
uint64
uvmalloc(pagetable_t pt, uint64 oldsz, uint64 newsz, int xperm)
{
  if(newsz < oldsz)
    return oldsz;
  uint64 a = PGROUNDUP(oldsz);
  for(; a < newsz; a += PGSIZE) {
    char *mem = kalloc();
    if(!mem)
      return 0;
    fill64(mem, 0, PGSIZE);
    if(mappages(pt, a, PGSIZE, (uint64)mem, PTE_W | PTE_U | xperm) < 0) {
      kfree(mem);
      return 0;
    }
  }
  return newsz;
}

/* shrink the address space from oldsz to newsz */
uint64
uvmdealloc(pagetable_t pt, uint64 oldsz, uint64 newsz)
{
  if(newsz >= oldsz)
    return oldsz;
  if(PGROUNDUP(newsz) < PGROUNDUP(oldsz))
    uvmunmap(pt, PGROUNDUP(newsz),
             (PGROUNDUP(oldsz) - PGROUNDUP(newsz)) / PGSIZE, 1);
  return newsz;
}

/* free the page-table pages of pt (leaves must already be gone).
 * Level-counted instead of flag-based like riscv's freewalk: a
 * read-only user leaf here is V|U which carries none of R|W|X. */
static void
freetables(pagetable_t pt, int level)
{
  for(int i = 0; i < 512; i++) {
    uint64 pde = pt[i];
    if(pde & PTE_V) {
      uint64 *child = (uint64 *)PTE2PA(pde);
      if(level > 0)
        freetables(child, level - 1);
    }
  }
  kfree(pt);
}

/* tear down the address space: leaves then tables */
void
uvmfree(pagetable_t pt, uint64 sz)
{
  if(sz > 0)
    uvmunmap(pt, 0, PGROUNDUP(sz) / PGSIZE, 1);
  freetables(pt, 2);
}

/* eager copy of [0, sz) from old into (pre-created) new; gaps
 * (sparse images, b12) are skipped whole-span, not page by page */
int
uvmcopy(pagetable_t old, pagetable_t new, uint64 sz)
{
  uint64 i;
  for(i = 0; i < sz; ) {
    uint64 span;
    uint64 *pte = walk_span(old, i, &span);
    if(i + span > sz)
      span = sz - i;
    if(!pte || !(*pte & PTE_V)) {
      i += span;                /* hole in a sparse image */
      continue;
    }
    void *mem = kalloc();
    if(!mem)
      goto err;
    if(mappages(new, i, PGSIZE, (uint64)mem, PTE_FLAGS(*pte)) < 0) {
      kfree(mem);
      goto err;
    }
    copy64(mem, (void *)PTE2PA(*pte), PGSIZE);
    i += PGSIZE;
  }
  return 0;
err:
  uvmunmap(new, 0, i / PGSIZE, 1);
  return -1;
}

/* clear the user bit (guard pages) */
void
uvmclear(pagetable_t pt, uint64 va)
{
  uint64 *pte = walk(pt, va, 0);
  if(pte)
    *pte &= ~((uint64)PTE_U);
}

/* ---- copy in/out over walkaddr, with lazy-fault materialisation:
 * a kernel copy onto a never-touched VMA page (a valloc'd buffer
 * handed to read()/recvfrom() before first use) resolves the page
 * exactly as a user-mode fault would, then retries ---- */

int
copyout(pagetable_t pt, uint64 dstva, char *src, uint64 len)
{
  uint64 n, va0, pa0;
  while(len > 0) {
    va0 = PGROUNDDOWN(dstva);
    pa0 = walkaddr(pt, va0);
    if(pa0 == 0){
      if(resolve_user_fault(va0, 15) < 0 || (pa0 = walkaddr(pt, va0)) == 0)
        return -1;
    }
    n = PGSIZE - (dstva - va0);
    if(n > len)
      n = len;
    copybytes((void *)(pa0 + (dstva - va0)), src, n);
    len -= n;
    src += n;
    dstva = va0 + PGSIZE;
  }
  return 0;
}

int
copyin(pagetable_t pt, char *dst, uint64 srcva, uint64 len)
{
  uint64 n, va0, pa0;
  while(len > 0) {
    va0 = PGROUNDDOWN(srcva);
    pa0 = walkaddr(pt, va0);
    if(pa0 == 0){
      if(resolve_user_fault(va0, 13) < 0 || (pa0 = walkaddr(pt, va0)) == 0)
        return -1;
    }
    n = PGSIZE - (srcva - va0);
    if(n > len)
      n = len;
    copybytes(dst, (void *)(pa0 + (srcva - va0)), n);
    len -= n;
    dst += n;
    srcva = va0 + PGSIZE;
  }
  return 0;
}

int
copyinstr(pagetable_t pt, char *dst, uint64 srcva, uint64 max)
{
  uint64 n, va0, pa0;
  int got_null = 0;
  while(got_null == 0 && max > 0) {
    va0 = PGROUNDDOWN(srcva);
    pa0 = walkaddr(pt, va0);
    if(pa0 == 0){
      if(resolve_user_fault(va0, 13) < 0 || (pa0 = walkaddr(pt, va0)) == 0)
        return -1;
    }
    n = PGSIZE - (srcva - va0);
    if(n > max)
      n = max;
    char *p = (char *)(pa0 + (srcva - va0));
    while(n > 0) {
      if(*p == '\0') {
        *dst = '\0';
        got_null = 1;
        break;
      }
      *dst = *p;
      n--;
      max--;
      p++;
      dst++;
    }
    srcva = va0 + PGSIZE;
  }
  return got_null ? 0 : -1;
}

uint64
arch_kva_to_pa(void *kva)
{
  /* kernel VAs are the DMW1 tag (0x9000...) riding on the physical
   * address: masking the tag off recovers the PA devices see */
  return (uint64)kva & ~KERNEL_DMW1_VA;
}
