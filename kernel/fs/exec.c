#include "types.h"
#include "param.h"
#include "arch.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "mm.h"
#include "../include/elf.h"
#include "thread.h"
#include "debug.h"
#include "mmap.h"
#include "vm.h"
#include "ext4fs.h"
#include "fcntl.h"

//动态链接器所需要的一些辅助信息数组（Auxiliary Vector)
// type: 类型 val:类型对应的值
#define ADD_AUXV(type, val) \
    aux[index++] = type;    \
    aux[index++] = val;

static int floadseg(pagetable_t pagetable, struct file *f, uint64 va, uint64 offset, uint sz);

/* ELF program-header flags (PF_X=1, PF_W=2, PF_R=4) -> PTE bits */
int flags2perm(int flags)
{
    /* RISC-V PTEs: W requires R; a page with neither is reserved */
    int perm = PTE_A | PTE_R;
    if(flags & 0x1)
      perm |= PTE_X;
    if(flags & 0x2)
      perm |= PTE_W;
    return perm;
}

int execve(char *path, char **argv, char **envp)
{
  
  char *s, *last;
  int i;
  uint64 off;
  int r = 0, index = 0;
  size_t rcnt = 0;
  uint64 argc, envc, sz = 0, sp, ustack[MAXARG], estack[MAXENV + 1], stackbase;
  struct elfhdr elf;
  struct proghdr ph;
  char interp_path[128];
  interp_path[0] = '\0';
  pagetable_t pagetable = 0, oldpagetable;
  
  struct proc *p = myproc();
  struct tcb *t = mythread();
  char abs_path[MAXPATH];
  struct file *f;
  struct file *interp = NULL;
  int need_dynamic = 0;
  uint64 prog_entry = 0, interp_base = 0;
  uint64 progh_base = 0;
  int first = 0;

  if((f = filealloc()) == 0)
    return -1;
  if (get_absolute_path(path, myproc()->cinfo->path, abs_path, sizeof(abs_path)) < 0) {
    /* the filealloc()ed ftable slot was leaked here too -- every
     * exec of an unresolvable path burned one NFILE slot (the
     * vfopen failure below already had this fixed) */
    fileclose(f, 0);
    return -ENOENT;
  }
  if((r = ext4_vfopen(f, abs_path, O_RDONLY)) != EOK) {
    /* the filealloc()ed ftable slot was leaked on every failed exec
     * (each exec burns one of the NFILE slots; after NFILE execs the
     * system can no longer open any file) */
    fileclose(f, 0);
    return -ENOENT;
  }
  if(((r = ext4_vfread(f, 0, (uint64) &elf, 0, sizeof(elf), &rcnt)) != EOK) ||
     (rcnt != sizeof(elf))) {
    /* errno, not a bare -1 (= EPERM): a short read is a broken
     * ELF, which is ENOEXEC (the kernel convention is -errno --
     * see syscall.c) */
    Log("ext4_fread failed %d, rcnt = %d, size of elf == %d", r, rcnt, sizeof(elf));
    ext4_vfclose(f);
    fileclose(f, 0);
    return -ENOEXEC;
  }
  if(elf.magic != ELF_MAGIC)
    goto bad;
  if(elf.machine != ARCH_ELF_MACHINE)
    /* wrong-arch binary (shared image skeleton carries the other
     * arch's applets -- see arch.h) */
    goto bad;
  if((pagetable = proc_pagetable(p)) == 0)
    goto bad;
  
  // Load program into memory.
  for(i=0, off=elf.phoff; i<elf.phnum; i++, off+=sizeof(ph)){

    if((r = ext4_vfread(f, 0, (uint64)&ph, off, sizeof(ph), &rcnt)) != EOK
                        || rcnt != sizeof(ph))
      goto bad;

    if(ph.type == ELF_PROG_INTERP) {
      /* the interpreter path is the string at [ph.off, ph.off+ph.filesz):
       * honor it instead of assuming one global linker path */
      if(ph.filesz == 0 || ph.filesz >= sizeof(interp_path))
        goto bad;
      if((r = ext4_vfread(f, 0, (uint64)interp_path, ph.off, ph.filesz, &rcnt)) != EOK
          || rcnt != ph.filesz)
        goto bad;
      interp_path[ph.filesz] = '\0';
      need_dynamic = 1;
    }
    if(ph.type != ELF_PROG_LOAD) {
      continue;
    }

    if(ph.memsz < ph.filesz) {
      goto bad;
    }
    if(ph.vaddr + ph.memsz < ph.vaddr) {
      goto bad;
    }
    /* the image must stay below the mmap window: a PT_LOAD reaching
     * up into [MMAP_MAX_ADDR_START, MAXVA) (trapframe / kernel-stack /
     * trampoline regions) would panic walk() ("walk") or mappages()
     * ("remap") -- a user-triggerable panic via a crafted ELF */
    if(ph.vaddr + ph.memsz > MMAP_MAX_ADDR_START) {
          goto bad;
    }
    uint64 sz1;
    // allocate and map memory for the segment into process' pagetable
    /* map with the segment's own permissions: the old unconditional
     * '| PTE_W' made the read-only text segment writable (no W^X) */
    /* OR semantics for overlapping LOAD segments: a later segment may
     * share a page with the already-mapped image (adjacent segments
     * packed into one page, or a crafted/corrupt ELF). Unmap only the
     * pages the new segment itself covers, then remap them with this
     * segment's permissions; mappings outside that range are kept.
     * The old code rejected any overlap with -ENOEXEC; letting
     * uvmalloc mappages() a mapped va again would panic("remap") --
     * a user-triggerable kernel panic. */
      uint64 lo = PGROUNDDOWN(ph.vaddr);
      uint64 segend = ph.vaddr + ph.memsz;
      if(segend > lo) {
        uint64 hi = PGROUNDUP(segend);
        uint64 top = PGROUNDUP(sz);
        /* page 0 stays mapped (the [0,sz) fully-mapped invariant:
         * uvmcopy/uvmunmap walk it) but supervisor-only, when the image
         * itself does not cover it: a user-accessible NULL page makes
         * every NULL-deref read silently return zero (and copyout to
         * "bad" pointer 1 succeed) instead of faulting. ELFs that
         * really load at page 0 (initcode) keep it user-accessible. */
        int nullpage_guard = (sz == 0 && lo >= 2 * PGSIZE);
        /* SPARSE segment loading (b12): map only the segment's own
         * pages [lo, segend), never the gap below it. The old
         * from=sz filled the whole [sz, segend) range -- fine for
         * low-base images, but a glibc binary's first PT_LOAD sits
         * at its default base 0x120000000: filling from sz meant
         * uvmalloc'ing 4.6GB of page tables and zero pages (and
         * failing -- busybox needed a -Ttext-segment=0x100000
         * rebuild to dodge it). With gaps, p->mm->sz now means "image
         * top" (highest mapped page), not "[0,sz) is fully
         * mapped"; every walker of [0,sz) must tolerate holes
         * (uvmcopy/uvmunmap skip them). */
        uint64 from = lo;
        if(lo < top) {
          /* overlap: free only this segment's own pages (and only the
           * ones actually mapped) -- they get re-loaded from the file
           * below. For standard ELFs vaddr == off mod PGSIZE, so a
           * page's leading bytes come from the previous segment's tail
           * in the file, exactly like page-granular mmap. Unmapping up
           * to the image top instead would leave holes below sz that
           * uvmunmap(0..sz) panics on at exit. */
          uvmunmap(pagetable, lo, ((hi < top ? hi : top) - lo) / PGSIZE, 1);
          from = lo;
        }
        if((sz1 = uvmalloc(pagetable, from, segend, flags2perm(ph.flags))) == 0) {
          goto bad;
        }
        if(nullpage_guard) {
          pte_t *pte0 = walk(pagetable, 0, 0);
          if(pte0 != 0 && (*pte0 & PTE_V))
            *pte0 &= ~PTE_U;
        }
        if(sz1 > sz)
          sz = sz1;
      }
    if(floadseg(pagetable, f, PGROUNDDOWN(ph.vaddr), PGROUNDDOWN(ph.off), ph.filesz + (ph.vaddr - PGROUNDDOWN(ph.vaddr))) < 0) {
      goto bad;
    }
    if(first == 0) {
      progh_base = PGROUNDDOWN(ph.vaddr);
      first = 1; 
    }
  }

  ext4_vfclose(f);
  fileclose(f, 0);
  f = 0; /* fully released; the bad path must not touch it again */

  if (need_dynamic) {
      struct elfhdr interp_elf;
      struct proghdr interp_ph;
      interp_base = PGROUNDUP(sz);
      if((interp = filealloc()) == 0) {
          Warn("filealloc failed for dynamic linker");
          goto bad;
      }
      // printf("[execve] dynamic link start, interp_base: %p\n", interp_base);

      if((r = ext4_vfopen(interp, interp_path, O_RDONLY)) != EOK) {
          Warn("ext4_vfopen2 failed %d", r);
          goto bad;
      }

      r = ext4_vfread(interp, 0, (uint64)&interp_elf, 0, sizeof(struct elfhdr), &rcnt);
      if (r != EOK || rcnt != sizeof(struct elfhdr))
          goto bad;
      if (interp_elf.magic != ELF_MAGIC) {
        Warn("ELF magic not match for dynamic linker");
        goto bad;
      }
      for (i = 0, off = interp_elf.phoff; i < interp_elf.phnum; i++, off += sizeof(struct proghdr))
      {
          r = ext4_vfread(interp, 0, (uint64)&interp_ph, off, sizeof(struct proghdr), &rcnt);
          if (r != EOK || rcnt != sizeof(struct proghdr))
              goto bad;
          if (interp_ph.type != ELF_PROG_LOAD)
              continue;
          if (interp_ph.memsz < interp_ph.filesz)
              goto bad;
          if (interp_ph.vaddr + interp_ph.memsz < interp_ph.vaddr)
              goto bad;
          uint64 sz1;
          /* sparse like the main image (b12): map the interpreter's
           * own segment pages, not the gap from the image top */
          uint64 iseg_lo = interp_base + PGROUNDDOWN(interp_ph.vaddr);
          uint64 iseg_hi = interp_base + interp_ph.vaddr + interp_ph.memsz;
          if ((sz1 = uvmalloc(pagetable, iseg_lo, iseg_hi, flags2perm(interp_ph.flags))) == 0)
              goto bad;
          if(sz1 > sz)
              sz = sz1;

          uint margin_size = 0;
          if ((interp_ph.vaddr % PGSIZE) != 0)
          {
              margin_size = interp_ph.vaddr % PGSIZE;
          }
          if (floadseg(pagetable, interp, interp_base + PGROUNDDOWN(interp_ph.vaddr), PGROUNDDOWN(interp_ph.off), interp_ph.filesz + margin_size) < 0)
              goto bad;
      }
      ext4_vfclose(interp);
      /* release the ftable slot too: the success path used to leak
       * one NFILE slot per DYNAMIC exec (the bad path below always
       * closed both; this one only closed the ext4 handle) */
      fileclose(interp, 0);
      interp = 0;   /* the bad path must not touch it again */
      prog_entry = interp_base + interp_elf.entry;
  } else
      prog_entry = elf.entry;
  // fix size, and allocate ustack and stack guard page
  p = myproc();
  /* the user stack is placed on top of the image: it must also fit
   * below the mmap window (64 stack pages + 1 guard, mirrored below)
   * or the stack uvmalloc would remap the trapframe window */
  if(PGROUNDUP(sz) + (64 + 1) * PGSIZE > MMAP_MAX_ADDR_START)
    goto bad;
  uint64 oldsz = p->mm->sz;

  // Allocate two pages at the next page boundary.
  // Make the first inaccessible as a stack guard.
  // Use the second as the user stack.

  uint64 sz1;
  sz = PGROUNDUP(sz);

  // Log("uvmalloc sz = %p, sz + 64 * PGSIZE = %p", sz, sz + 64 * PGSIZE);
  if((sz1 = uvmalloc(pagetable, sz, sz + 64 * PGSIZE, PTE_W)) == 0)
    goto bad;
  sz = sz1;
  uvmclear(pagetable, sz - 64 * PGSIZE);
  sp = sz;
  stackbase = sp - 63 * PGSIZE;
  
  // if((sz1 = map_ustack(pagetable, sz, 63)) == 0)
  //     goto bad;
  // sp = sz1;
  // stackbase = sp - 63 * PGSIZE;

  // Log("execve: sz = %p, sp = %p, stackbase = %p", sz, sp, stackbase);
  sp -= 16;
  // push environment strings
  for (envc = 0; envp[envc]; envc++)
  {
      if (envc >= MAXENV)
          goto bad;
      sp -= strlen(envp[envc]) + 1;
      sp -= sp % 16; // riscv sp must be 16-byte aligned
      if (sp < stackbase)
          goto bad;
      if (copyout(pagetable, sp, envp[envc], strlen(envp[envc]) + 1) < 0)
          goto bad;
      estack[envc] = sp;
  }
  
  estack[envc] = 0;

  // Push argument strings, prepare rest of stack in ustack.
  for(argc = 0; argv[argc]; argc++) {
    if(argc >= MAXARG)
      goto bad;
    sp -= strlen(argv[argc]) + 1;
    sp -= sp % 16; // riscv sp must be 16-byte aligned
    if(sp < stackbase)
      goto bad;
    if(copyout(pagetable, sp, argv[argc], strlen(argv[argc]) + 1) < 0)
      goto bad;
    ustack[argc] = sp;
  }
  ustack[argc] = 0;

  // Load AUX vectors
  /* AT_EXECFN points at the executable path string, and AT_RANDOM at
   * 16 real random bytes (glibc dereferences it for the stack canary;
   * the old code left the 16 bytes as untouched zeros). Both strings
   * live above the aux array so they stay valid for the whole process
   * lifetime. Push order (high -> low): execfn string, alignment pad,
   * 16 random bytes, aux array, envp[], argv[], argc. */
  uint64 aux[MAX_AT * 2];
  sp -= strlen(path) + 1;
  if(sp < stackbase)
    goto bad;
  if(copyout(pagetable, sp, path, strlen(path) + 1) < 0)
    goto bad;
  uint64 at_execfn_sp = sp;
  sp -= sp % 16; /* re-align before the fixed-size records */
  sp -= 16;
  if(sp < stackbase)
    goto bad;
  uint64 at_random_sp = sp;
  {
    char rnd[16];
    for (int ri = 0; ri < 16; ri++)
      rnd[ri] = (char)randkernel();
    if(copyout(pagetable, sp, rnd, 16) < 0)
      goto bad;
  }
  ADD_AUXV(AT_PAGESZ, PGSIZE);
  ADD_AUXV(AT_PHDR, elf.phoff + progh_base);
  ADD_AUXV(AT_PHENT, elf.phentsize);
  ADD_AUXV(AT_PHNUM, elf.phnum);
  ADD_AUXV(AT_BASE, need_dynamic ? interp_base : 0);
  ADD_AUXV(AT_ENTRY, elf.entry);
  ADD_AUXV(AT_UID, 0);
  ADD_AUXV(AT_EUID, 0);
  ADD_AUXV(AT_GID, 0);
  ADD_AUXV(AT_EGID, 0);
  ADD_AUXV(AT_SECURE, 0);
  ADD_AUXV(AT_RANDOM, at_random_sp);
  ADD_AUXV(AT_EXECFN, at_execfn_sp);
  ADD_AUXV(AT_NULL, 0);

  //三个向量的压栈顺序：AUX -> envp -> argv,argc
  // 1. AUX vector, 已经16字节对齐
  sp -= sizeof(aux);
  if (sp < stackbase)
      goto bad;
  if (copyout(pagetable, sp, (char *)aux, sizeof(aux)) < 0)
      goto bad;

// push the array of envp[] pointers.
  sp -= (envc + 1) * sizeof(uint64);
  // sp -= sp % 16;
  // t->trapframe->a2 = sp;
  if (sp < stackbase)
      goto bad;
  if (copyout(pagetable, sp, (char *)estack, (envc + 1) * sizeof(uint64)) < 0)
      goto bad;

  // push the array of argv[] pointers.
  sp -= (argc+1) * sizeof(uint64);
  // sp -= sp % 16;
  if(sp < stackbase)
    goto bad;
  if(copyout(pagetable, sp, (char *)ustack, (argc+1)*sizeof(uint64)) < 0)
    goto bad;
  
  // now free other threads
  // and transfer trapframe
  /* ORDERING (the C4 audit): free_allother_threads_group and
   * transfer_trapframe are the POINT OF NO RETURN -- after the
   * transfer the trapframe window lives in the NEW pagetable, so a
   * later goto bad would drop it from the new table while the old
   * table no longer maps it: the exec-failure return through
   * usertrapret would write the trapframe at an unmapped VA and
   * take the kernel down. Every fallible step (the argc push, the
   * sharer's fresh-mm alloc) now runs BEFORE them, so nothing
   * below can fail. */
  // push the argc.
  sp -= sizeof(uint64);
  if (sp < stackbase)
    goto bad;
  if (copyout(pagetable, sp, (char *)&argc, sizeof(uint64)) < 0)
    goto bad;

  // arguments to user main(argc, argv): a1 = the argv pointer
  // array (sp BEFORE the argc push below it)
  t->trapframe->a1 = sp + sizeof(uint64);

  // Save program name for debugging.
  for(last=s=path; *s; s++)
    if(*s == '/')
      last = s+1;
  safestrcpy(p->name, last, sizeof(p->name));

  /* Tear down the OLD address space's mmap VMA ranges before
   * switching page tables: fork/clone copy faulted-in VMA pages into
   * the child (proc_copy_vma_pages), and VMA ranges live above p->mm->sz
   * where neither this exec's uvmunmap(0..sz) nor proc_freepagetable
   * ever reaches -- leaving their leaf PTEs in the old page table
   * panicked freewalk() ("freewalk: leaf") on the next exec of a
   * fork child. freeprocvm() unmaps (and writes back file VMAs) using
   * the still-current p->mm->pagetable, releases the VMA descriptors
   * and empties the list. */
  /* b18: a CLONE_VM sharer's exec detaches it from the shared mm
   * (the survivors keep it untouched -- no writeback, no unmap)
   * and gives the exec a fresh private one; an exclusive mm is
   * torn down in place as before */
  /* the fresh mm is PRE-ALLOCATED here (the last fallible step)
   * but only SWAPPED IN after transfer_trapframe below: the
   * transfer reads t->p->mm->pagetable, which must still be the
   * old (shared) table -- installing the fresh mm first handed
   * the transfer a NULL pagetable (kerneltrap in walk_span) */
  struct mm_struct *nmm = 0;
  if(p->mm->refcnt > 1) {
    if((nmm = kmalloc(sizeof(struct mm_struct))) == 0)
      goto bad;   /* nothing torn down yet: the plain bad path frees
                     the new image's table and files */
    memset(nmm, 0, sizeof(struct mm_struct));
    nmm->refcnt = 1;
    initlock(&nmm->lock, "mm_lock");
    INIT_LIST_HEAD(&nmm->vma_list);   /* VMA list empty: no freeprocvm */
  }

  free_allother_threads_group(t);
  transfer_trapframe(t, pagetable);

  /* nothing below can fail: the commit */
  if(nmm) {
    /* the fresh mm goes in under wait_lock and wakes the parent:
     * a vfork parent (b29) is sleeping on its own chan waiting for
     * exactly this detach -- the waitpid discipline (condition
     * change and wakeup under the same lock the sleeper checks
     * under, no lost wake). Harmless for ordinary sharers: waking
     * a chan with no sleeper is free, and a waitpid sleeper on the
     * same chan just re-checks and sleeps again. */
    acquire(&wait_lock);
    __sync_fetch_and_add(&p->mm->refcnt, -1);  /* drop the share */
    p->mm = nmm;
    thread_wakeup_chan(p->parent);
    release(&wait_lock);
  } else {
    freeprocvm(p);
  }


  // Commit to the user image.
  /* (a CLONE_VM sharer's p->mm is the FRESH one from the branch
   * above: its pagetable is still 0 -- the old table belongs to
   * the survivors and must NOT be freed here. oldpagetable stays 0
   * for that case; the free below is gated on it. An exclusive mm
   * carries the old table's pointer as before.) */
  oldpagetable = p->mm->pagetable;
  p->mm->pagetable = pagetable;
  p->mm->mmid = __sync_fetch_and_add(&mm_next_id, 1); /* new mm incarnation */
  p->mm->asid = mm_alloc_asid();
  p->mm->sz = sz;
  /* fresh mmap area for the new image: max_vma still pointed below
   * the old program's last mapping */
  p->mm->max_vma = MMAP_MAX_ADDR_START;
  // Log("exec: %s, sz = %p", p->name, sz);
  t->trapframe->epc = prog_entry;
  t->trapframe->sp = sp; // initial stack pointer
// #ifdef __DEBUG_EXEC
//   Log("check elf.entry = %p", elf.entry);
//   walk_va(pagetable, elf.entry);
// #endif
  if(oldpagetable)
    proc_freepagetable(oldpagetable, oldsz, 1);

  // close the file with flag O_CLOEXEC
  for(i = 0; i < NOFILE; i++) {
    if (p->fdt->ofile[i] && p->fdt->ofile[i]->flags & O_CLOEXEC) {
      fileclose(p->fdt->ofile[i], 1);
      p->fdt->ofile[i] = 0;
    }
  }

  // return argc; // this ends up in a0, the first argument to main(argc, argv)
  
  // start.S in glibc expects a0 to store the address of the dynamic linker destructor
  // NULL now 
  return 0; 

  bad:
  if(pagetable)
    proc_freepagetable(pagetable, sz, 1);
  if(f) {
    ext4_vfclose(f);
    fileclose(f, 0);
  }
  if(interp) {
    ext4_vfclose(interp);
    fileclose(interp, 0);
  }
  /* -ENOEXEC (not a bare -1 = EPERM): every way into `bad` is a
   * broken or non-executable image -- bad header, bad phdrs,
   * segments that do not fit below the mmap window, argv/envp
   * that do not fit the 63-page user stack. The early returns
   * above carry their own -errno (ENOENT/ENOEXEC). */
  return -ENOEXEC;

}

static int floadseg(pagetable_t pagetable, struct file *f, uint64 va, uint64 offset, uint sz){
  uint i, n;
  int r = 0;
  size_t rcnt = 0;
  uint64 pa;
  uint64 oi; /* file offset cursor */
  if ((va % PGSIZE) != 0)
    panic("loadseg: va must be page aligned");

  for (i = 0, oi = 0; i < sz; i += PGSIZE, oi += PGSIZE)
  {
    pa = walkaddr(pagetable, va + i);
    if (pa == 0)
        panic("loadseg: address should exist");
    if (sz - i < PGSIZE)
        n = sz - i;
    else
        n = PGSIZE;
    r = ext4_vfread(f, 0, (uint64) pa, offset + oi, n, &rcnt);
    if (r != EOK || rcnt != n)
        return -1;
  }

  return 0;

} 