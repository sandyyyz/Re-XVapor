#include "debug.h"
#include "param.h"
#include "types.h"
#include "memlayout.h"
#include "elf.h"
#include "arch.h"
#include "defs.h"
#include "proc.h"
#include "thread.h"
#include "kalloc.h"

/*
 * the kernel's page table.
 */
pagetable_t kernel_pagetable;

extern char etext[];  // kernel.ld sets this to end of kernel code.

extern char trampoline[]; // trampoline.S

/* Allocate the static kernel-stack window (KSTACK_PAGE pages per
 * tcb, with a guard page after each) into the kernel page table.
 * Lifted out of the generic proc.c in b10-6. */
void
thread_mapstacks(pagetable_t kpgtbl)
{
  extern struct tcb tcb_pool[];   /* thread.c, NTHREADS of them */
  struct tcb *t;

  for(t = tcb_pool; t < &tcb_pool[NTHREADS]; t++) {
    // !!! here just allocate one page for each thread's kernel stack
    // but map it to KSTACK_PAGE * PGSIZE!!!!
    char *pa = NULL;
    uint64 va = KSTACK((int) (t - tcb_pool));
    for(int i = 0; i < KSTACK_PAGE; i++) {
      if((pa = (char*)kzalloc()) == NULL) {
        panic("thread_mapstacks: kstack alloc failed");
      }
      if(mappages(kpgtbl, va + i * PGSIZE, PGSIZE, (uint64)pa, PTE_R | PTE_W) < 0) {
        panic("thread_mapstacks: mappages failed");
      }
    }
  }
}

// Make a direct-map page table for the kernel.
pagetable_t
kvmmake(void)
{
  pagetable_t kpgtbl;

  // kalloc 填充 1
  kpgtbl = (pagetable_t) kalloc();
  memset(kpgtbl, 0, PGSIZE);

  kvmmap(kpgtbl, FINISHER_BASE, FINISHER_BASE, PGSIZE, PTE_R | PTE_W);
  // uart registers
  kvmmap(kpgtbl, UART0, UART0, PGSIZE, PTE_R | PTE_W);

  // virtio mmio disk interface
  kvmmap(kpgtbl, VIRTIO0, VIRTIO0, PGSIZE, PTE_R | PTE_W);

  // PLIC
  kvmmap(kpgtbl, PLIC, PLIC, 0x400000, PTE_R | PTE_W);

  // map kernel text executable and read-only.
  kvmmap(kpgtbl, KERNBASE, KERNBASE, (uint64)etext-KERNBASE, PTE_R | PTE_X);

  // map kernel data and the physical RAM we'll make use of.
  kvmmap(kpgtbl, (uint64)etext, (uint64)etext, PHYSTOP-(uint64)etext, PTE_R | PTE_W);

  // map the trampoline for trap entry/exit to
  // the highest virtual address in the kernel.
  kvmmap(kpgtbl, TRAMPOLINE, (uint64)trampoline, PGSIZE, PTE_R | PTE_X);

  // allocate and map a kernel stack for each process.
  thread_mapstacks(kpgtbl);
  
  return kpgtbl;
}

// Initialize the one kernel_pagetable
void
kvminit(void)
{
  kernel_pagetable = kvmmake();
}

// Switch h/w page table register to the kernel's page table,
// and enable paging.
void
kvminithart()
{
  // wait for any previous writes to the page table memory to finish.
  sfence_vma();

  // 指向内核页表的基址
  w_satp(MAKE_SATP(kernel_pagetable));

  // flush stale entries from the TLB.
  sfence_vma();
}

// Return the address of the PTE in page table pagetable
// that corresponds to virtual address va.  If alloc!=0,
// create any required page-table pages.
//
// The risc-v Sv39 scheme has three levels of page-table
// pages. A page-table page contains 512 64-bit PTEs.
// A 64-bit virtual address is split into five fields:
//   39..63 -- must be zero.
//   30..38 -- 9 bits of level-2 index.
//   21..29 -- 9 bits of level-1 index.
//   12..20 -- 9 bits of level-0 index.
//    0..11 -- 12 bits of byte offset within the page.
// 返回最后一层PTE地址
pte_t *
walk(pagetable_t pagetable, uint64 va, int alloc)
{
  if(va >= MAXVA)
    panic("walk");

  for(int level = 2; level > 0; level--) {
    pte_t *pte = &pagetable[PX(level, va)];
    if(*pte & PTE_V) { 
      // 如果有效位为1
      pagetable = (pagetable_t)PTE2PA(*pte);
    } else {
      //不需分配页表，则直接返回
      // 否则分配pagetable
      if(!alloc || (pagetable = (pde_t*)kalloc()) == 0)
        return 0;
      // 清空页
      memset(pagetable, 0, PGSIZE);
      // pte指向新分配页
      // 且有效位置1
      *pte = PA2PTE(pagetable) | PTE_V;
    }
  }
  // 返回了最后一层PTE的地址
  return &pagetable[PX(0, va)];
}

/// @brief check if va is mapped in pagetable
/// @param pagetable given pagetable 
/// @param va  given va
// 封装的针对有效用户页的walk
// 但是返回物理地址，而不是叶pte
// Look up a virtual address, return the physical address,
// or 0 if not mapped.
// Can only be used to look up user pages.
uint64
walkaddr(pagetable_t pagetable, uint64 va)
{
  pte_t *pte;
  uint64 pa;

  if(va >= MAXVA)
    return 0;

  pte = walk(pagetable, va, 0);
  if(pte == 0)
    return 0;
  if((*pte & PTE_V) == 0)
    return 0;
  if((*pte & PTE_U) == 0)
    return 0;
  pa = PTE2PA(*pte);
  return pa;
}

// mappages()->walk()->lazy_allocate;
// add a mapping to the kernel page table.
// only used when booting.
// does not flush TLB or enable paging.
void
kvmmap(pagetable_t kpgtbl, uint64 va, uint64 pa, uint64 sz, int perm)
{
  if(mappages(kpgtbl, va, sz, pa, perm) != 0)
    panic("kvmmap");
}

// 在pagetable中为起始为va大小为size的页
// 创建以pa为物理页起始地址的映射
// 权限为perm
// Create PTEs for virtual addresses starting at va that refer to
// physical addresses starting at pa. va and size might not
// be page-aligned. Returns 0 on success, -1 if walk() couldn't
// allocate a needed page-table page.
int
mappages(pagetable_t pagetable, uint64 va, uint64 size, uint64 pa, int perm)
{


  uint64 a, last;
  pte_t *pte; // uint64

  if(size == 0)
    panic("mappages: size");
  
  // 向下取整va
  a = PGROUNDDOWN(va);
  // 一个PGSIZE大小
  last = PGROUNDDOWN(va + size - 1);
  // 映射完整个size
  for(;;){
    // 指定alloc = 1
    // 分配失败
    if((pte = walk(pagetable, a, 1)) == 0)
      return -1;
    if(*pte & PTE_V)
      // 已有有效映射，禁止重映射
      panic("mappages: remap");
    // 设置最后一级映射关系
    *pte = PA2PTE(pa) | perm | PTE_V;
    if(a == last)
      break;
    // 可能需要映射多个页
    // 按PGSIZE递增，不可能冲突(除非size非常非常大？)
    // 按照映射规则构造PTE
    a += PGSIZE;
    pa += PGSIZE;
  }
  return 0;
}
// pte == 0
// Remove npages of mappings starting from va. va must be

/* probe va's leaf PTE for a [0, sz) walker: when the mapping (or an
 * intermediate table) is absent, return 0 and set *span to the
 * bytes the absent level covers (1GB for a missing level-2 entry,
 * 2MB for a missing level-1 entry) -- loongarch's twin (b12) */
static pte_t *
walk_span(pagetable_t pagetable, uint64 va, uint64 *span)
{
  for(int level = 2; level > 0; level--) {
    pte_t *pte = &pagetable[PX(level, va)];
    if((*pte & PTE_V) == 0) {
      *span = 1UL << PXSHIFT(level);
      return 0;
    }
    pagetable = (pagetable_t)PTE2PA(*pte);
  }
  *span = PGSIZE;
  return &pagetable[PX(0, va)];
}

// page-aligned. The mappings must exist.
// Optionally free the physical memory.
// Sparse images (b12): [0, sz) can carry gaps; absent spans are
// skipped whole (a missing mid-table covers 1GB / 2MB -- see
// walk_span), not page by page.
void
uvmunmap(pagetable_t pagetable, uint64 va, uint64 npages, int do_free)
{
  uint64 a, end;
  pte_t *pte;

  if((va % PGSIZE) != 0)
    panic("uvmunmap: not aligned");

  end = va + npages*PGSIZE;
  for(a = va; a < end; ){
    uint64 span;
    pte = walk_span(pagetable, a, &span);
    if(a + span > end)
      span = end - a;
    if(pte == 0 || (*pte & PTE_V) == 0){
      a += span;                /* absent span: skip whole */
      continue;
    }
    if(PTE_FLAGS(*pte) == PTE_V)
      // 叶PTE末12位应该是0？
      panic("uvmunmap: not a leaf");
    if(do_free){
      uint64 pa = PTE2PA(*pte);
      kfree((void*)pa);
    }
    *pte = 0;
    a += PGSIZE;
  }
  /* b17: with the trampoline skipping the satp write for the same
   * address space, unmapping no longer gets a free full TLB flush
   * from every user return -- invalidate explicitly (the loongarch
   * twin drops each page with invtlb_va as it goes) */
  sfence_vma();
}

// create an empty user page table.
// returns 0 if out of memory.
pagetable_t
uvmcreate()
{
  pagetable_t pagetable;
  pagetable = (pagetable_t) kalloc();
  if(pagetable == 0)
    return 0;
  memset(pagetable, 0, PGSIZE);
  return pagetable;
}

// user initcode ?
// Load the user initcode into address 0 of pagetable,
// for the very first process.
// sz must be less than a page.
void
uvmfirst(pagetable_t pagetable, uchar *src, uint sz)
{
  char *mem;
  // uint64 sz1 = PGROUNDUP(sz);

  // if(sz >= PGSIZE) {
  //   Warn("uvmfirst: sz >= PGSIZE, sz %p", sz);
  //   panic("uvmfirst: more than a page");
  // }

  // mem = kalloc();
  // memset(mem, 0, PGSIZE);
  // mappages(pagetable, 0, PGSIZE, (uint64)mem, PTE_W|PTE_R|PTE_X|PTE_U);
  // memmove(mem, src, sz);
  for(uint64 i = 0; i < sz; i += PGSIZE){
    mem = kalloc();
    if(mem == 0)
      panic("uvmfirst: kalloc failed");
    memset(mem, 0, PGSIZE);
    if(mappages(pagetable, i, PGSIZE, (uint64)mem, PTE_W|PTE_R|PTE_X|PTE_U) != 0){
      kfree(mem);
      panic("uvmfirst: mappages failed");
    }
    memmove(mem, src + i, PGSIZE < sz - i ? PGSIZE : sz - i);
  }  
}

// 增长进程空间？
// 1. 为新的进程空间分配内存
// 2. 为新的虚拟内存创建映射
// Allocate PTEs and physical memory to grow process from oldsz to
// newsz, which need not be page aligned.  Returns new size or 0 on error.
uint64
uvmalloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz, int xperm)
{
  char *mem;
  uint64 a;

  if(newsz < oldsz)
    return oldsz;

  oldsz = PGROUNDUP(oldsz);
  for(a = oldsz; a < newsz; a += PGSIZE){
    //增长进程空间
    mem = kalloc();
    if(mem == 0){
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
    memset(mem, 0, PGSIZE);
    //为新的页创建物理映射
    if(mappages(pagetable, a, PGSIZE, (uint64)mem, PTE_R|PTE_U|xperm) != 0){
      kfree(mem);
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
  }
  return newsz;
}

// 只能用于减少进程空间
// 1.解除页映射(解除过程中do_free)
// Deallocate user pages to bring the process size from oldsz to
// newsz.  oldsz and newsz need not be page-aligned, nor does newsz
// need to be less than oldsz.  oldsz can be larger than the actual
// process size.  Returns the new process size.
uint64
uvmdealloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz)
{
  // 减少进程空间
  if(newsz >= oldsz)
    return oldsz;

  if(PGROUNDUP(newsz) < PGROUNDUP(oldsz)){
    int npages = (PGROUNDUP(oldsz) - PGROUNDUP(newsz)) / PGSIZE;
    uvmunmap(pagetable, PGROUNDUP(newsz), npages, 1);
  }

  return newsz;
}

// Recursively free page-table pages.
// All leaf mappings must already have been removed.
void
freewalk(pagetable_t pagetable)
{
  // there are 2^9 = 512 PTEs in a page table.
  for(int i = 0; i < 512; i++){
    pte_t pte = pagetable[i];
    // 有效位为1且RWX权限均为0
    // && 优先级最低
    if((pte & PTE_V) && (pte & (PTE_R|PTE_W|PTE_X)) == 0){
      // this PTE points to a lower-level page table.
      uint64 child = PTE2PA(pte);
      freewalk((pagetable_t)child);
      pagetable[i] = 0;
    } else if(pte & PTE_V){
      panic("freewalk: leaf");
    }
    //若均无效且无权限(到达已经被移除的叶映射节点)，则不会继续往下递归
  }
  kfree((void*)pagetable);
}

// Free user memory pages,
// then free page-table pages.
void
uvmfree(pagetable_t pagetable, uint64 sz)
{
  if(sz > 0)
    uvmunmap(pagetable, 0, PGROUNDUP(sz)/PGSIZE, 1);
  freewalk(pagetable);
}

// Given a parent process's page table, copy
// its memory into a child's page table.
// Copies both the page table and the
// physical memory.
// returns 0 on success, -1 on failure.
// frees any allocated pages on failure.
int
uvmcopy(pagetable_t old, pagetable_t new, uint64 sz)
{
  pte_t *pte;
  uint64 pa, i;
  uint flags;
  char *mem;

  for(i = 0; i < sz; ){
    /* sparse images (b12): gaps in [0, sz) are skipped whole-span */
    uint64 span;
    pte = walk_span(old, i, &span);
    if(i + span > sz)
      span = sz - i;
    if(pte == 0 || (*pte & PTE_V) == 0){
      i += span;
      continue;
    }
    pa = PTE2PA(*pte);
    flags = PTE_FLAGS(*pte);
    if((mem = kalloc()) == 0)
      goto err;
    // 复制父进程内存
    memmove(mem, (char*)pa, PGSIZE);
    // 建立子进程映射
    if(mappages(new, i, PGSIZE, (uint64)mem, flags) != 0){
      kfree(mem);
      goto err;
    }
    i += PGSIZE;
  }
  return 0;

 err:
  uvmunmap(new, 0, i / PGSIZE, 1);
  return -1;
}

// mark a PTE invalid for user access.
// used by exec for the user stack guard page.
void
uvmclear(pagetable_t pagetable, uint64 va)
{
  pte_t *pte;
  
  pte = walk(pagetable, va, 0);
  if(pte == 0)
    panic("uvmclear");
  *pte &= ~PTE_U;
}


// 在pagetable中找dstva对应pa,将src开始len长字节copy到pa
// Copy from kernel to user.
// Copy len bytes from src to virtual address dstva in a given page table.
// Return 0 on success, -1 on error.
int
copyout(pagetable_t pagetable, uint64 dstva, char *src, uint64 len)
{
  uint64 n, va0, pa0;
  while(len > 0){
    va0 = PGROUNDDOWN(dstva);
    pa0 = walkaddr(pagetable, va0);
    if(pa0 == 0){
      /* kernel write to a lazily-mapped user page (e.g. a valloc'd
       * buffer never touched before read()/recvfrom()): materialize
       * it exactly as a user-mode fault would, then retry */
      if(resolve_user_fault(va0, 15) < 0 || (pa0 = walkaddr(pagetable, va0)) == 0)
        return -1;
    }
    n = PGSIZE - (dstva - va0);
    if(n > len)
      n = len;
    memmove((void *)(pa0 + (dstva - va0)), src, n);

    len -= n;
    src += n;
    dstva = va0 + PGSIZE;
  }
  return 0;
}

// dst -- pa
// srcva -- va
// Copy from user to kernel.
// Copy len bytes to dst from virtual address srcva in a given page table.
// Return 0 on success, -1 on error.
int
copyin(pagetable_t pagetable, char *dst, uint64 srcva, uint64 len)
{
  uint64 n, va0, pa0;

  while(len > 0){
    va0 = PGROUNDDOWN(srcva);
    pa0 = walkaddr(pagetable, va0);
    if(pa0 == 0){
      /* see copyout: lazily-mapped user page, materialize + retry */
      if(resolve_user_fault(va0, 13) < 0 || (pa0 = walkaddr(pagetable, va0)) == 0)
        return -1;
    }
    n = PGSIZE - (srcva - va0);
    if(n > len)
      n = len;
    memmove(dst, (void *)(pa0 + (srcva - va0)), n);

    len -= n;
    dst += n;
    srcva = va0 + PGSIZE;
  }
  return 0;
}

// Copy a null-terminated string from user to kernel.
// Copy bytes to dst from virtual address srcva in a given page table,
// until a '\0', or max.
// Return 0 on success, -1 on error.
int
copyinstr(pagetable_t pagetable, char *dst, uint64 srcva, uint64 max)
{
  uint64 n, va0, pa0;
  int got_null = 0;

  while(got_null == 0 && max > 0){
    va0 = PGROUNDDOWN(srcva);
    pa0 = walkaddr(pagetable, va0);
    if(pa0 == 0)
      return -1;
    n = PGSIZE - (srcva - va0);
    if(n > max)
      n = max;

    char *p = (char *) (pa0 + (srcva - va0));
    while(n > 0){
      if(*p == '\0'){
        *dst = '\0';
        got_null = 1;
        break;
      } else {
        *dst = *p;
      }
      --n;
      --max;
      p++;
      dst++;
    }

    srcva = va0 + PGSIZE;
  }
  if(got_null){
    return 0;
  } else {
    return -1;
  }
}



/// @brief allocate PGSIEZE memory for trapframe and map it to thread TRAMPFRAME space
/// @return trapframe pointer
/// @param pagetable user pagetable
/// @param thread_idx thread index
struct trapframe *uvm_thread_trapframe(pagetable_t pagetable, int thread_idx) {
    paddr_t pa = (paddr_t)kzalloc();

    if (mappages(pagetable, THREAD_TRAPFRAME(thread_idx), PGSIZE, pa, PTE_R | PTE_W) < 0) {
        kfree((void *)pa);
        return NULL;
    }
    
    return (struct trapframe *)pa;
}

/**
 * @brief allocate and map user stack, including ummaping a guard page.
 * 
 * @param pagetable user pagetable
 * @param stack_low low address of user stack
 * @param pages pages to allocate for user stack, not including the guard page
 * @return uint64 stack high address
 */
uint64 map_ustack(pagetable_t pagetable, uint64 stack_low, int pages) {
  uint64 stack_low_aligned = PGROUNDUP(stack_low);
  uint64 stack_high = stack_low_aligned + (pages + 1) * PGSIZE;
  uint64 sz1;
  Log("map_ustack: stack_low_aligned %p, stack_high %p, pages %d", stack_low_aligned, stack_high, pages);
  if((sz1 = uvmalloc(pagetable, stack_low_aligned, stack_high, PTE_W)) == 0) {
    return 0; // allocation failed
  }
  uvmclear(pagetable, stack_low_aligned); // clear the stack guard page
  return sz1; // return the new high address of the stack
}
uint64
arch_kva_to_pa(void *kva)
{
  /* QEMU riscv virt maps RAM at physical 0x80000000 and the kernel
   * is linked/loaded at the same address: kernel VA == PA for every
   * address the allocator hands out. */
  return (uint64)kva;
}
