#include "types.h"
#include "mmap.h"
#include "defs.h"
#include "proc.h" 
#include "arch.h"
#include "debug.h"

/* ---- shared anonymous mappings (MAP_SHARED|MAP_ANONYMOUS) ----
 * A refcounted set of physical pages, shared verbatim across fork:
 * every process maps the SAME pages RW. Pages are allocated eagerly
 * at mmap time and freed when the last VMA goes away. */

static struct shmem *shmem_new(uint64 npages)
{
    struct shmem *s;
    uint64 i, ndir;

    if(npages == 0 || npages > SHMEM_MAX_PAGES)
        return 0;
    ndir = (npages + SHMEM_PPG - 1) / SHMEM_PPG;
    if((s = (struct shmem *)kmalloc(sizeof(*s) + ndir * sizeof(void *))) == 0)
        return 0;
    s->ref = 1;
    s->npages = npages;
    s->ndir = ndir;
    for(i = 0; i < ndir; i++)
        s->ppdir[i] = 0;
    for(i = 0; i < npages; i++) {
        if((i % SHMEM_PPG) == 0 &&
           (s->ppdir[i / SHMEM_PPG] = kmalloc(PGSIZE)) == 0)
            goto bad;
        {
            void *pg = kalloc();
            if(pg == 0)
                goto bad;
            shmem_page_set(s, i, pg);
            memset(pg, 0, PGSIZE);
        }
    }
    return s;

 bad:
    while(i-- > 0)
        if(shmem_page(s, i))
            kfree(shmem_page(s, i));
    for(i = 0; i < ndir; i++)
        if(s->ppdir[i])
            kfree(s->ppdir[i]);
    kfree(s);
    return 0;
}

static void shmem_put(struct shmem *s)
{
    uint64 i;

    if(s == 0)
        return;
    if(--s->ref > 0)
        return;
    for(i = 0; i < s->npages; i++)
        if(shmem_page(s, i))
            kfree(shmem_page(s, i));
    for(i = 0; i < s->ndir; i++)
        if(s->ppdir[i])
            kfree(s->ppdir[i]);
    kfree(s);
}

/* fill a freshly-placed VMA_SHMEM: create the shared page set and
 * map it eagerly into p. Call with p->mm->lock held and the vma
 * linked into the list (kalloc/mappages do not sleep). On failure
 * the caller must undo the placement. */
static int vma_init_shmem(struct proc *p, struct vma_struct *vma)
{
    uint64 npages = (vma->vm_end - vma->vm_start) / PGSIZE;
    uint64 i, flags = PROT2PTE_FLAGS(vma->prot) | PTE_U;

    if((vma->shmem = shmem_new(npages)) == 0)
        return -ENOMEM;
    for(i = 0; i < npages; i++) {
        if(mappages(p->mm->pagetable, vma->vm_start + i * PGSIZE,
                    PGSIZE, (uint64)shmem_page(vma->shmem, i), flags) < 0) {
            while(i-- > 0)
                uvmunmap(p->mm->pagetable, vma->vm_start + i * PGSIZE, 1, 0);
            shmem_put(vma->shmem);
            vma->shmem = 0;
            return -ENOMEM;
        }
    }
    return 0;
}

/* is this a shared-anon mapping request? */
#define IS_SHMEM_FLAGS(flags) (((flags) & MAP_ANONYMOUS) && ((flags) & MAP_SHARED))

static uint64 allocvma() {
    struct vma_struct *vma = (struct vma_struct *)kalloc();
    if (vma == 0) {
        return 0;
    }
    memset(vma, 0, sizeof(struct vma_struct));
    return (uint64)vma;
}

/**
 * @brief find a given address in the vma list of a process
 * 
 * @param p process 
 * @param addr virtual address
 * @return pointer to the vma struct, 0 if not found 
 * @attention call with mm lock held
 */
struct vma_struct *find_vma(struct proc *p, uint64 addr) {
    struct vma_struct *vma;
    list_for_each_entry(vma, &p->mm->vma_list, vma_list) {
        if (vma->vm_start <= addr && vma->vm_end > addr) {
            return vma;
        }
    }
    return 0;
}

/**
 * @brief copy the vma list of a process to another process
 * 
 * @param p process
 * @param np new process
 * @return return 0 if success, -1 if failed
 * @attention call with two processes' mm lock held
 */
int proc_copy_vma(struct proc *p, struct proc *np) {
    struct vma_struct *vma, *nvma, *tmp;
    list_for_each_entry_safe(vma, tmp, &p->mm->vma_list, vma_list) {
        if((nvma = (struct vma_struct *)allocvma()) == 0) {
            goto bad;
        }
        *nvma = *vma;
        /* anonymous VMAs have no backing file (vma->file == NULL):
         * dereferencing it unconditionally panicked the kernel on
         * fork-after-mmap(MAP_ANONYMOUS) */
        if (nvma->type == VMA_FILE && nvma->file)
            nvma->file->ref++;
        if (nvma->type == VMA_SHMEM && nvma->shmem)
            nvma->shmem->ref++; /* child shares the page set */
        list_add_tail(&nvma->vma_list, &np->mm->vma_list);
    }
    return 0;
bad:
    /* np is a fresh process: its vma list contains only what we just
     * copied, so rolling the whole list back is safe */
    list_for_each_entry_safe(nvma, tmp, &np->mm->vma_list, vma_list) {
        if (nvma->type == VMA_FILE && nvma->file) {
            nvma->file->ref--;
            nvma->file = 0;
        }
        if (nvma->type == VMA_SHMEM) {
            shmem_put(nvma->shmem);
            nvma->shmem = 0;
        }
        list_del(&nvma->vma_list);
        kfree((void *)nvma);
    }
    return -1;
}
/**
 * @brief free process vm
 * 
 * @param p process
 * @attention call without mm lock held
 */
void freeprocvm(struct proc *p) {
    struct vma_struct *vma, *next;
    list_for_each_entry_safe(vma, next, &p->mm->vma_list, vma_list) {
        mmap_writeback_unmapf(p, p->mm->pagetable, vma, vma->vm_end - vma->vm_start);
        /* drop the file-table reference the VMA held. fileclose()
         * decrements the ref and runs the full cleanup when it drops
         * to zero (plain ref-- leaked the ext4 file state) */
        if (vma->type == VMA_FILE && vma->file) {
            fileclose(vma->file, 0);
            vma->file = 0;
        }
        struct shmem *s = (vma->type == VMA_SHMEM) ? vma->shmem : 0;
        vma->shmem = 0;
        acquire(&p->mm->lock);
        list_del(&vma->vma_list);
        release(&p->mm->lock);
        shmem_put(s); /* frees pages when the last sharer dies */
        kfree(vma);
        vma = 0;
    }
}

/**
 * @brief eagerly copy every faulted-in page of p's VMAs into np's page
 * table. VMA ranges live at high addresses that uvmcopy() (bounded by
 * p->sz) never touches, so after fork the child would page-fault into
 * FRESH zero pages instead of a copy of the parent's data. Copying the
 * present pages eagerly preserves fork() semantics for private
 * mappings (a COW implementation can replace this later).
 *
 * @param p parent (source)
 * @param np child (destination)
 * @return 0 on success, -1 on allocation failure (child mappings may be
 *         partially copied; the caller aborts the fork)
 * @attention call with both p->mm->lock and np->mm->lock held
 */
int proc_copy_vma_pages(struct proc *p, struct proc *np) {
    struct vma_struct *vma;
    uint64 va;
    list_for_each_entry(vma, &p->mm->vma_list, vma_list) {
        if (vma->type == VMA_SHMEM) {
            /* shared anonymous mapping: map the SAME physical pages
             * (refcounted by the shmem object) instead of copying */
            uint64 flags = PROT2PTE_FLAGS(vma->prot) | PTE_U;
            uint64 i, npages = (vma->vm_end - vma->vm_start) / PGSIZE;
            for (i = 0; i < npages; i++) {
                if (mappages(np->mm->pagetable, vma->vm_start + i * PGSIZE,
                             PGSIZE, (uint64)shmem_page(vma->shmem, i), flags) < 0)
                    return -1;
            }
            continue;
        }
        for (va = vma->vm_start; va < vma->vm_end; va += PGSIZE) {
            pte_t *pte = walk(p->mm->pagetable, va, 0);
            if (pte == 0 || (*pte & PTE_V) == 0)
                continue; /* never faulted in */
            uint64 pa = PTE2PA(*pte);
            uint64 flags = PTE_FLAGS(*pte);
            char *mem = kalloc();
            if (mem == 0)
                return -1;
            memmove(mem, (char *)pa, PGSIZE);
            if (mappages(np->mm->pagetable, va, PGSIZE, (uint64)mem, flags) < 0) {
                kfree(mem);
                return -1;
            }
        }
    }
    return 0;
}
uint64 sys_mmap(void) {
    /* come in like :
     * void *mmap(void addr, size_t length, int prot, int flags, int fd, off_t offset);*/
    uint64 addr;
    int length;
    int prot;
    int flags;
    int fd;
    int offset;
    struct file *fp;


    argaddr(0, &addr);
    argint(1, &length);
    argint(2, &prot);
    argint(3, &flags);
    if(flags & MAP_ANONYMOUS) {
        fd = -1;
        fp = NULL;
    } else {
        if(argfd(4, &fd, &fp) < 0) {
            Warn("sys_mmap: argfd failed");
            return -1;
        }
    }
    argint(5, &offset);

    return do_mmap(addr, length, prot, flags, fd, fp, offset);
}
uint64 sys_munmap(void) {
    /**
     * come in like :
     * munmap(uint64 addr, int len)
     */

    uint64 addr;
    int len;

    argaddr(0, &addr);
    argint(1, &len);
    return do_munmap(addr, len);
    
}
/**
 * @brief map a file to the virtual memory of a process
 * 
 * @param addr given address
 * @param length length of the file
 * @param prot protection of the memory
 * @param flags mapping flags, use to determine the behavior of the mapping
 * @param fd file descriptor, if -1, the mapping is anonymous
 * @param fp file pointer, NUll if fd is -1
 * @param offset offset in the file
 * @return return the start address of the mapping, -1 if failed
 */
/* Unmap the pages covering [from, to) of vma; write back dirty
 * MAP_SHARED file pages at their file offsets. Pages may be absent
 * (lazy VMA, never faulted in) - skip those. */
/* any PTE modification other cpus may hold cached translations for
 * (unmap): bump the mm's TLB generation so the per-cpu check in
 * usertrapret flushes instead of trusting a matching pagetable
 * pointer -- invtlb only invalidates the LOCAL cpu's copies (see
 * arch/loongarch/trap.c, b16). Map-inserts (demand fill) do NOT
 * bump: a VA absent from the table was never cached. */
static inline void mm_tlb_dirty(mm_struct_t *mm)
{
    __sync_fetch_and_add(&mm->tlb_gen, 1);
    /* SMP: the lazy per-cpu gen check only runs at the next
     * usertrapret -- a user-mode thread on another cpu would keep
     * using its stale entries until then. IPI the other cpus NOW
     * and wait for the flush (b24, kernel/mm/shootdown.c) */
    mm_tlb_shootdown();
}

static void vma_unmap_pages(struct proc *p, pagetable_t pagetable,
                            struct vma_struct *vma,
                            uint64 from, uint64 to)
{
    struct file *fp = vma->file;
    uint64 va;
    mm_tlb_dirty(p->mm);

    for(va = PGROUNDDOWN(from); va < to && va < vma->vm_end; va += PGSIZE) {
        pte_t *pte;
        if(va < vma->vm_start)
            continue; /* PGROUNDDOWN may dip below the vma */
        pte = walk(pagetable, va, 0);
        if(pte == 0 || !(*pte & PTE_V))
            continue;
        if((*pte & PTE_D) && (vma->flags & MAP_SHARED) &&
           vma->type == VMA_FILE && fp)
            filewrite(fp, 1, va, PGSIZE, vma->offset + (va - vma->vm_start));
        /* shmem pages are shared: unmap only, the object owns them */
        uvmunmap(pagetable, va, 1, vma->type != VMA_SHMEM);
    }
}

/* MAP_FIXED: place the mapping at exactly [addr, addr+len), replacing
 * whatever is mapped there. The dynamic linker needs this to lay DSO
 * segments at their link-time addresses inside a reserved span.
 * Overlapping VMAs are shrunk/split (or removed) and their pages
 * unmapped, like a munmap followed by an exact-place mmap. */
static uint64 do_mmap_fixed(uint64 addr, uint64 length, uint64 prot,
                            uint64 flags, uint64 fd,
                            __nullable struct file *fp, uint64 offset)
{
    struct proc *p = myproc();
    struct vma_struct *vma, *nvma, *tmp;
    struct vma_struct *dead[32];
    struct file *deadfile[32];
    int ndead = 0;
    uint64 end;

    if(addr == 0 || addr % PGSIZE != 0 || length == 0)
        return -EINVAL;
    end = addr + PGROUNDUP(length);
    if(end < addr) /* wraparound */
        return -EINVAL;
    /* stay inside the mmap window: below it live the image/stack,
     * above it the trapframe/kernel-stack/trampoline regions */
    if(addr < MMAP_END_ADDRESS || end > MMAP_MAX_ADDR_START)
        return -ENOMEM;

    acquire(&p->mm->lock);
    list_for_each_entry_safe(vma, tmp, &p->mm->vma_list, vma_list) {
        uint64 lo = vma->vm_start < addr ? addr : vma->vm_start;
        uint64 hi = vma->vm_end > end ? end : vma->vm_end;
        if(lo >= hi)
            continue; /* no overlap */
        if(vma->vm_start >= addr && vma->vm_end <= end) {
            /* fully covered: unlink it, unmap its pages afterwards */
            list_del(&vma->vma_list);
            if(ndead < 32) {
                dead[ndead] = vma;
                deadfile[ndead] = (vma->type == VMA_FILE) ? vma->file : 0;
                if(deadfile[ndead])
                    deadfile[ndead]->ref++; /* pin past the lock */
                ndead++;
            } else {
                /* pool overflow: unmap inline is unsafe (file I/O
                 * sleeps); refuse rather than corrupt */
                release(&p->mm->lock);
                return -ENOMEM;
            }
        } else if(vma->vm_start < addr && vma->vm_end > end) {
            /* the range splits the vma in three: keep both tails */
            if((nvma = (struct vma_struct *)allocvma()) == 0) {
                release(&p->mm->lock);
                return -ENOMEM;
            }
            *nvma = *vma;
            nvma->vm_start = end;
            nvma->offset = vma->offset + (end - vma->vm_start);
            if(nvma->type == VMA_FILE && nvma->file)
                nvma->file->ref++;
            if(nvma->type == VMA_SHMEM && nvma->shmem)
                nvma->shmem->ref++; /* split tail: another VMA */
            list_add_tail(&nvma->vma_list, &p->mm->vma_list);
            vma->vm_end = addr;
        } else if(vma->vm_start < addr) {
            /* keep the head */
            vma->vm_end = addr;
        } else {
            /* keep the tail */
            vma->offset = vma->offset + (end - vma->vm_start);
            vma->vm_start = end;
        }
    }
    release(&p->mm->lock);

    /* page cleanup outside the lock: file I/O sleeps */
    for(int i = 0; i < ndead; i++) {
        vma_unmap_pages(p, p->mm->pagetable, dead[i], dead[i]->vm_start, dead[i]->vm_end);
        if(deadfile[i])
            fileclose(deadfile[i], 0);
        if(dead[i]->type == VMA_SHMEM) {
            struct shmem *s = dead[i]->shmem;
            dead[i]->shmem = 0;
            shmem_put(s);
        }
        kfree((void *)dead[i]);
    }

    if((vma = (struct vma_struct *)allocvma()) == 0)
        return -ENOMEM;
    acquire(&p->mm->lock);
    vma->vm_start = addr;
    vma->vm_end = end;
    vma->valid = 1;
    vma->prot = prot;
    vma->flags = flags;
    vma->fd = fd;
    vma->file = fp;
    vma->offset = offset;
    if(IS_SHMEM_FLAGS(flags)) {
        vma->type = VMA_SHMEM;
    } else if(flags & MAP_ANONYMOUS) {
        vma->type = VMA_ANONYMOUS;
    } else {
        vma->type = VMA_FILE;
        vma->file->ref++;
    }
    list_add_tail(&vma->vma_list, &p->mm->vma_list);
    if(vma->type == VMA_SHMEM && vma_init_shmem(p, vma) < 0) {
        list_del(&vma->vma_list);
        release(&p->mm->lock);
        kfree((void *)vma);
        return -ENOMEM;
    }
    release(&p->mm->lock);
    return vma->vm_start;
}

uint64 do_mmap(uint64 addr, uint64 length, uint64 prot, uint64 flags, uint64 fd, __nullable struct file *fp, uint64 offset) {

    struct proc *p = myproc();

    if(flags & MAP_FIXED)
        return do_mmap_fixed(addr, length, prot, flags, fd, fp, offset);
    struct vma_struct *vma;
    // printf("fp->writeable: %d\n", fp->writable);
    // printf("fp->flags: %d\n", fp->flags);

    if(fp && !IS_WRITABLE(fp->flags) && ((prot & PROT_WRITE) && flags & MAP_SHARED)) {
        return -EACCES;
    }

    if((vma = (struct vma_struct *)allocvma()) == 0) {
        return -ENOMEM;
    }
    acquire(&p->mm->lock);
    /* validate the new range BEFORE touching p->mm->max_vma: the old
     * code updated max_vma first and bailed out without restoring it,
     * permanently losing address space on every failed mmap */
    uint64 new_max = PGROUNDDOWN(p->mm->max_vma - length);
    if(new_max < MMAP_END_ADDRESS) {
        release(&p->mm->lock);
        Warn("mmap: out of memory\n");
        kfree((void *)vma);
        return -ENOMEM;
    }
    vma->vm_end = PGROUNDDOWN(p->mm->max_vma);
    vma->vm_start = new_max;
    vma->valid = 1;
    vma->prot = prot;
    vma->flags = flags;
    vma->fd = fd;
    vma->file = fp;
    vma->offset = offset;
    p->mm->max_vma = new_max;
    if(IS_SHMEM_FLAGS(flags)) {
        vma->type = VMA_SHMEM;
    } else if(flags & MAP_ANONYMOUS) {
        // fp = NULL. fd = -1 or 0. just ignore
        vma->type = VMA_ANONYMOUS;
    } else {
        vma->type = VMA_FILE;
        vma->file->ref++;
    }
    list_add_tail(&vma->vma_list, &p->mm->vma_list);
    if(vma->type == VMA_SHMEM && vma_init_shmem(p, vma) < 0) {
        list_del(&vma->vma_list);
        p->mm->max_vma = vma->vm_end; /* placement rolled back */
        release(&p->mm->lock);
        kfree((void *)vma);
        return -ENOMEM;
    }
    release(&p->mm->lock);
    return vma->vm_start;
}
/**
 * @brief write back the dirty pages of a vma to the file, unmap and free the pages
 * 
 * @param vma vma 
 * @param pgtable pagetable
 * @param len length of the vma want to unmap
 * @return return 0 if success, -1 if failed
 */
int mmap_writeback_unmapf(struct proc *p, pagetable_t pgtable, struct vma_struct *vma, int len) {
    pte_t *pte;
    uint64 va;
    struct file *fp = vma->file;
    mm_tlb_dirty(p->mm);
    for(va = PGROUNDDOWN(vma->vm_start); va < vma->vm_start + len  && va < vma->vm_end; va += PGSIZE) {
        /* walk() returns NULL when the intermediate page-table page was
         * never created (range never faulted in); that used to be a
         * kernel panic reachable from munmap on a lazily-untouched
         * mapping. Use the pagetable PARAMETER, not myproc()'s. */
        pte = walk(pgtable, va, 0);
        if(pte == 0) {
            continue;
        }
        // the page could not be mapped and allocated because never access by the thread, then never reach mmap pgfault handler
        if(!(*pte) || !(*pte & PTE_V)) {
            continue;
        }
        if((*pte & PTE_D) && (vma->flags & MAP_SHARED) && (vma->type == VMA_FILE)) {
        // dirty page, write back at the offset this page represents in
        // the file (the old fp->fpos writeback corrupted mappings with
        // a non-zero base offset)
        filewrite(fp, 1, va, PGSIZE, vma->offset + (va - vma->vm_start));
        }
        /* shmem pages are shared: unmap only, the object owns them */
        uvmunmap(pgtable, va, 1, vma->type != VMA_SHMEM);
    }
    acquire(&p->mm->lock);
    vma->vm_start += len;
    release(&p->mm->lock);

    return 0;
}

int do_munmap(uint64 addr, int len) {
    struct proc *p = myproc();
    struct vma_struct *vma;

    // TODO: 
    // if we don't acquire &p->mm->lock, how can we protect the vma?...
    // but if we acquire it, here is a potential deadlock that another thread is holding the file inode lock
    // and waiting for the mm lock, and we are holding the mm lock and waiting for the file inode lock...
    // when we sleep and waiting file inode lock..
    // but is that possible?... maybe holding a spinlock when sleep is not always a bad thing...
    // just never hold a spinlock when sleep right now in thread_sched()...

    acquire(&p->mm->lock);
    vma = find_vma(p, addr);
    release(&p->mm->lock);

    if(vma == 0) {
        // release(&p->mm->lock);
        return -1;
    }
    mmap_writeback_unmapf(p, p->mm->pagetable, vma, len);
    // free vma if it's empty
    acquire(&p->mm->lock);
    if(vma->vm_start >= vma->vm_end) {
        if(vma->type == VMA_FILE && vma->file) {
            release(&p->mm->lock);
            fileclose(vma->file, 0);
            vma->file = 0;
            acquire(&p->mm->lock);
        }
        if(vma->type == VMA_SHMEM) {
            struct shmem *s = vma->shmem;
            vma->shmem = 0;
            list_del(&vma->vma_list);
            release(&p->mm->lock);
            shmem_put(s); /* frees pages when the last sharer dies */
            acquire(&p->mm->lock);
        } else {
            list_del(&vma->vma_list);
        }
        kfree((void *)vma);
        /* recycle the address space: do_mmap carves mappings
         * top-down from p->mm->max_vma and never looked back, so
         * repeated mmap/munmap cycles (lmbench lat_mmap hammers
         * them) exhausted the 1GB mmap window with spurious
         * out-of-memory. When a mapping is removed, pull max_vma
         * back up to the top of the remaining mappings. */
        {
            struct vma_struct *v, *top = 0;
            list_for_each_entry(v, &p->mm->vma_list, vma_list) {
                if(top == 0 || v->vm_end > top->vm_end)
                    top = v;
            }
            p->mm->max_vma = top ? top->vm_end : MMAP_MAX_ADDR_START;
        }
    }
    release(&p->mm->lock);
    return 0;
}

/* perm == PERM_DROP (-1): remove the mapping and free the page.
 * Used for PROT_NONE inside a VMA, where munmap/freeprocvm skip
 * absent PTEs anyway. PROT_NONE on non-VMA memory (heap/stack)
 * must NOT drop the mapping: exit runs uvmunmap(0..sz) over it and
 * panics on holes -- there the page is mapped supervisor-only
 * (PTE_U cleared) instead: user access still faults (and is killed
 * by pgfault_handler) but the leaf stays valid. A PTE with neither
 * R nor W nor X is a reserved encoding on RISC-V (hardware faults,
 * uvmunmap panics "not a leaf") and is never written. */
#define PERM_DROP ((uint64)-1) /* sentinel: drop the mapping */

static int setperm(pagetable_t pagetable, uint64 va, uint64 perm)
{
    pte_t *pte;

    if (va >= MAXVA)
        return -1;

    pte = walk(pagetable, va, 0);
    if (pte == 0 || (*pte & PTE_V) == 0)
        return 0;
    if ((*pte & PTE_U) == 0)
        return -1;
    if (perm == PERM_DROP) {
        kfree((void *)PTE2PA(*pte));
        *pte = 0;
        return 0;
    }
    /* replace the R/W/X bits instead of only OR-ing the new ones in:
     * mprotect(..., PROT_NONE) must be able to REMOVE permissions */
    if (perm & PTE_U) {
        *pte = (*pte & ~(PTE_R | PTE_W | PTE_X)) | perm;
    } else {
        /* supervisor-only leaf: user access still faults, the PTE
         * stays a valid leaf for uvmunmap */
        *pte = (*pte | PTE_R) & ~(PTE_U | PTE_W | PTE_X);
    }
    return 0;
}

/* split `vma` so that [addr, end) becomes its own VMA (up to two
 * splits: head, mid, tail), with the file/shmem references and the
 * per-piece offsets fixed up. Returns the VMA covering [addr, end),
 * or 0 on allocation failure (the list is then unchanged). */
static struct vma_struct *vma_split_range(struct proc *p, struct vma_struct *vma,
                                          uint64 addr, uint64 end)
{
    struct vma_struct *mid = vma, *nvma;

    if(addr <= vma->vm_start && end >= vma->vm_end)
        return vma;             /* nothing to split off */

    acquire(&p->mm->lock);
    /* head: [vma->vm_start, addr) stays, mid starts at addr */
    if(vma->vm_start < addr) {
        if((nvma = (struct vma_struct *)allocvma()) == 0)
            goto fail;
        *nvma = *vma;
        nvma->vm_start = addr;
        nvma->offset = vma->offset + (addr - vma->vm_start);
        if(nvma->type == VMA_FILE && nvma->file)
            nvma->file->ref++;
        if(nvma->type == VMA_SHMEM && nvma->shmem)
            nvma->shmem->ref++;
        list_add_tail(&nvma->vma_list, &p->mm->vma_list);
        vma->vm_end = addr;
        mid = nvma;
    }
    /* tail: [end, mid->vm_end) becomes its own VMA */
    if(mid->vm_end > end) {
        if((nvma = (struct vma_struct *)allocvma()) == 0)
            goto fail;           /* head split stays, mid is still right */
        *nvma = *mid;
        nvma->vm_start = end;
        nvma->offset = mid->offset + (end - mid->vm_start);
        if(nvma->type == VMA_FILE && nvma->file)
            nvma->file->ref++;
        if(nvma->type == VMA_SHMEM && nvma->shmem)
            nvma->shmem->ref++;
        list_add_tail(&nvma->vma_list, &p->mm->vma_list);
        mid->vm_end = end;
    }
    release(&p->mm->lock);
    return mid;

fail:
    release(&p->mm->lock);
    return 0;
}

int do_mprotect(uint64 addr, int size, int prot) {
    struct proc *p = myproc();
    struct vma_struct *vma;
    struct vma_struct *mid = 0;
    uint64 perm;
    int pgnum;
    uint64 va = addr;

    acquire(&p->mm->lock);
    vma = find_vma(p, addr);
    int inside_vma = (vma != 0 && vma->vm_start <= addr
                      && vma->vm_end >= addr + size);
    release(&p->mm->lock);
    if(!inside_vma)
        goto notbymmap; /* not by mmap, just set the permission */
    /* mprotect covering a PART of a (possibly much larger) VMA must
     * split the covered range into its own VMA first: the old code
     * flipped the WHOLE vma's prot -- ld.so's 16KB PROT_NONE pass
     * over a segment hole turned a 1.4MB RX mapping PROT_NONE and
     * the loader died reading the ELF header of the very mapping it
     * had just created */
    if(inside_vma) {
        uint64 lo = PGROUNDDOWN(addr);
        uint64 hi = PGROUNDUP(addr + size);
        mid = vma_split_range(p, vma, lo, hi);
        if(mid == 0)
            return -ENOMEM;
        acquire(&p->mm->lock);
        mid->prot = prot;
        release(&p->mm->lock);
    }

notbymmap:
    /* round the page count UP: PGROUNDDOWN(size)/PGSIZE left the last
     * partial page unprotected */
    pgnum = (PGROUNDUP(addr + size) - PGROUNDDOWN(addr)) / PGSIZE;
    perm = PROT2PTE_FLAGS(prot);
    if (perm & (PTE_R | PTE_W | PTE_X))
        perm |= PTE_U;
    else if (inside_vma)
        perm = PERM_DROP;   /* PROT_NONE inside a VMA: drop the PTE */
    else
        perm = PTE_R;       /* heap/stack: supervisor-only leaf */

    for(int i = 0; i < pgnum; i++, va += PGSIZE) {
        if(perm != PERM_DROP) {
            /* a bad address from user space must not take down the kernel
             * (this used to panic with "out of maxva or not user page") */
            if (setperm(p->mm->pagetable, va, perm) != 0)
                return -1;
            continue;
        }
        /* PROT_NONE inside a VMA drops the mapping page by page,
         * mirroring vma_unmap_pages' ownership rules: a SHMEM page
         * belongs to the shmem object -- detach only, the object
         * frees it when it dies (freeing here had shmem_put free it
         * a SECOND time, and the twice-linked freelist later handed
         * a live page out as a free one); a dirty MAP_SHARED file
         * mapping is written back before the page goes; only
         * mapping-owned pages are freed outright. Runs outside
         * mm->lock, like vma_unmap_pages (filewrite sleeps). */
        pte_t *pte = walk(p->mm->pagetable, va, 0);
        if(pte == 0 || !(*pte & PTE_V))
            continue;         /* never faulted in: nothing to drop */
        if(mid && mid->type == VMA_FILE && (mid->flags & MAP_SHARED) &&
           mid->file && (*pte & PTE_D))
            filewrite(mid->file, 1, va, PGSIZE,
                      mid->offset + (va - mid->vm_start));
        uvmunmap(p->mm->pagetable, va, 1,
                 !(mid && mid->type == VMA_SHMEM));
    }
    /* rewritten leaves must not linger as stale TLB entries: a
     * PROT_NONE page whose old entry still answers reads passes the
     * protection check it exists for (loongarch: no satp reload
     * flushes on the user return) */
    arch_tlb_flush_all();
    /* local flush is not enough on SMP: other cpus may hold stale
     * entries for the rewritten leaves (see mm_tlb_dirty) */
    mm_tlb_dirty(p->mm);
    return 0;
}
/**
 * @brief mprotect() changes the access protections for the calling
       process's memory pages containing any part of the address range in
       the interval [addr, addr+size-1].  addr must be aligned to a page
       boundary.
 * @property int mprotect(void addr[.size], size_t size, int prot);
 * @return On success, mprotect() return zero.  On error,
       these system calls return -1, and errno is set to indicate the
       error.
 */
uint64 sys_mprotect(void) {
    uint64 addr;
    int size;
    int prot;

    argaddr(0, &addr);
    argint(1, &size);
    argint(2, &prot);
    return do_mprotect(addr, size, prot);
}

/* madvise(2) advice values (the Linux/glibc ABI) */
#define MADV_NORMAL      0
#define MADV_RANDOM     1
#define MADV_SEQUENTIAL 2
#define MADV_WILLNEED   3
#define MADV_DONTNEED   4
#define MADV_FREE       8

/* madvise: MADV_DONTNEED zaps the range's pages (dirty MAP_SHARED
 * file pages are written back first, shmem pages are only detached
 * -- the object owns them, the content survives; private anon/file
 * pages are freed): the next access refaults, zeros for anonymous
 * memory, the FILE's content for a private file mapping (private
 * modifications are discarded, exactly Linux's semantics).
 * MADV_WILLNEED prefaults file-backed pages (read-ahead); anonymous
 * memory has nothing to read ahead. The read-ahead hints
 * (NORMAL/RANDOM/SEQUENTIAL/FREE) are honoured as no-ops -- there
 * is no read-ahead layer to tune, but only on a mapped range. */
static int
do_madvise(uint64 addr, uint64 len, int advice)
{
    struct proc *p = myproc();
    struct vma_struct *vma;
    struct vma_struct *hits[32];
    uint64 lo[32], hi[32];
    int nhits = 0, i;
    uint64 end, va;

    if(addr % PGSIZE != 0 || len == 0)
        return -EINVAL;
    end = addr + PGROUNDUP(len);
    if(end < addr)
        return -EINVAL;
    switch(advice){
    case MADV_NORMAL:
    case MADV_RANDOM:
    case MADV_SEQUENTIAL:
    case MADV_FREE:
    case MADV_WILLNEED:
    case MADV_DONTNEED:
        break;
    default:
        return -EINVAL;
    }

    /* collect the overlapping VMAs under the mm lock, then act
     * WITHOUT it -- the page work sleeps (file I/O), the same
     * pattern as do_munmap */
    acquire(&p->mm->lock);
    list_for_each_entry(vma, &p->mm->vma_list, vma_list) {
        if(vma->vm_end <= addr)
            continue;
        if(vma->vm_start >= end)
            break;
        if(nhits >= 32)
            break;
        hits[nhits] = vma;
        lo[nhits] = vma->vm_start > addr ? vma->vm_start : addr;
        hi[nhits] = vma->vm_end < end ? vma->vm_end : end;
        nhits++;
    }
    release(&p->mm->lock);
    if(nhits == 0)
        return -ENOMEM;   /* Linux: no VMA covers the range */

    switch(advice){
    case MADV_DONTNEED:
        for(i = 0; i < nhits; i++)
            vma_unmap_pages(p, p->mm->pagetable, hits[i], lo[i], hi[i]);
        break;
    case MADV_WILLNEED:
        for(i = 0; i < nhits; i++) {
            if(hits[i]->type != VMA_FILE || hits[i]->file == 0)
                continue;
            for(va = PGROUNDDOWN(lo[i]); va < hi[i]; va += PGSIZE)
                resolve_user_fault(va, 13); /* read-fault it in */
        }
        break;
    default:
        break;
    }
    return 0;
}

uint64 sys_madvise(void) {
    uint64 addr;
    uint64 len;
    int advice;

    argaddr(0, &addr);
    argaddr(1, &len);
    argint(2, &advice);
    return do_madvise(addr, len, advice);
}

/* Materialize the page for a user address: the generic trap paths
 * (riscv pgfault, loongarch PIL/PIS/PIF) and copyin/copyout call
 * this on a missing page. cause: 12 = exec, 13 = read, 15 = write
 * (the scause encoding riscv traps hand in; loongarch maps
 * EC_PIF/EC_PIL/EC_PIS onto them). Returns 0 if the page is now
 * present, -1 if no VMA covers va, the access violates it, or the
 * mapping failed -- callers turn that into EFAULT (copy paths) or
 * SIGSEGV (trap paths: the default action kills the group, a
 * handler may fix the mapping and resume).
 *
 * Formerly arch/riscv/trap.c's private copy (the OOM/mappages
 * failure paths killed the group directly; they now return -1 and
 * the trap path delivers the same default-kill through SIGSEGV --
 * the net behavior is unchanged). */
int
resolve_user_fault(uint64 va, int cause)
{
  struct vma_struct *vma;
  struct proc *p = myproc();

  acquire(&p->mm->lock);
  if(!(vma = find_vma(p, va))) {
    release(&p->mm->lock);
    return -1;
  }
  /* access-type check against the VMA's permissions: a permission
   * violation (write to a read-only mapping, any access to
   * PROT_NONE) must not try to map the page (mappages would panic
   * "remap" on the already-mapped page): deliver SIGSEGV (SEGV_ACCERR)
   * instead -- the default action kills the group, a handler may
   * mprotect the mapping and resume */
  if((cause == 15 && !(vma->prot & PROT_WRITE)) ||
     (cause == 13 && !(vma->prot & PROT_READ)) ||
     (cause == 12 && !(vma->prot & PROT_EXEC))) {
    release(&p->mm->lock);
    return -1;
  }
  /* page already present + access allowed by the VMA: a permission
   * fault on a mapped page (PTE disagrees with the VMA, e.g. after
   * mprotect) -- only a signal is a safe answer */
  {
    pte_t *pte = walk(p->mm->pagetable, va, 0);
    if(pte != 0 && (*pte & PTE_V)) {
      release(&p->mm->lock);
      return -1;
    }
  }
  /* shared anonymous mapping with a dropped PTE (e.g. mprotect
   * PERM_DROP): remap the shmem's page for this offset -- a fresh
   * zero page would break the sharing */
  if(vma->type == VMA_SHMEM && vma->shmem) {
    uint64 idx = (va - vma->vm_start) / PGSIZE;
    if(idx < vma->shmem->npages) {
      if(mappages(p->mm->pagetable, va, PGSIZE,
                  (uint64)shmem_page(vma->shmem, idx),
                  PROT2PTE_FLAGS(vma->prot) | PTE_U) < 0) {
        release(&p->mm->lock);
        return -1;
      }
      release(&p->mm->lock);
      return 0;
    }
  }
  char* mem;
  if(!(mem = kzalloc())) {
    release(&p->mm->lock);
    return -1;
  }
  /* map with the VMA's protection only: the old code OR-ed PTE_X into
   * every page (W^X violation: PROT_READ|PROT_WRITE mappings became
   * executable) */
  int perm = PROT2PTE_FLAGS(vma->prot) | PTE_U;
  struct file* fp = vma->file;
  uint64 fileoff = vma->offset + (va - vma->vm_start); /* was just
      va - vm_start, ignoring vma->offset: any non-zero-offset file
      mapping read the wrong bytes */
  int is_file = (vma->type == VMA_FILE) && fp != NULL;
  if (is_file) {
    /* pin the file: fp is used after releasing mm.lock, racing with
     * a concurrent munmap that would otherwise drop the last ref */
    filedup(fp);
  }
  if(mappages(p->mm->pagetable, va, PGSIZE, (uint64)mem, perm) != 0) {
    release(&p->mm->lock);
    kfree(mem);
    return -1;
  }
  release(&p->mm->lock);
  if(!is_file) {
    // anonymous vma, just return
    return 0;
  }
  size_t rcnt = 0;
  if(fp->fops->read(fp, 1, va, fileoff, PGSIZE, &rcnt) != 0) {
    fileclose(fp, 0);
    return -1;
  }
  fileclose(fp, 0);
  return 0;
}

