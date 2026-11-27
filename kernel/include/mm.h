#ifndef __MM_H
#define __MM_H

#include "types.h"
#include "list.h"

typedef struct mm_struct {
    /* the break: the top of the image+heap span uvmcopy/growproc
     * manage. Lives in the mm (not proc) since CLONE_VM shares it:
     * a brk in one sharer moves every sharer (b23) */
    uint64 sz;
    uint64 max_vma; // max vma virtual address can used, make sure down side of this address is free
    list_head_t vma_list;
    spinlock_t lock;
    pagetable_t pagetable; // user pagetable
    /* monotonically unique per mm incarnation (allocproc / exec):
     * page-table PAGES are recycled through the allocator, so the
     * pagetable POINTER alone cannot tell a recycled table from the
     * table another cpu last flushed for -- with gen counters
     * copied at fork the pair can match across DIFFERENT mms and
     * skip a needed flush (b16, lifecycle_test's forked children
     * executed through the dead /bin/true's stale TLB entries) */
    uint64 mmid;
    /* hardware address-space id for this mm incarnation (0 =
     * degraded: flush on every switch). ASIDs isolate TLB entries
     * between mms so a switch does not flush the whole TLB; the
     * allocator degrades to 0 when the hardware pool is exhausted
     * (b17). */
    uint64 asid;
    /* bumped on every PTE modification that can invalidate cached
     * translations on OTHER cpus (unmap, permission rewrite); the
     * per-cpu TLB-state check in usertrapret compares it so a
     * process migrating between cpus never resumes on stale
     * entries (see docs/FIXES.md b16) */
    volatile uint64 tlb_gen;
    /* cross-process CLONE_VM shares the WHOLE mm (pagetable, VMA
     * list, lock, asid, gen): the owning process allocates it, the
     * sharers' p->mm point at the same object. Freed by the LAST
     * user (b18). */
    volatile int refcnt;
} mm_struct_t;
extern uint64 mm_next_id;
uint64 mm_alloc_asid(void);  /* kernel/proc/proc.c */

#endif