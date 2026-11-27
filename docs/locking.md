# Locking discipline on Re-XVapor

The lock inventory and the ordering/usage rules that keep it
deadlock-free. Each rule below was paid for by a real hang or
corruption -- the narrative is in the referenced [FIXES.md](FIXES.md)
entry. If you add a lock, add it here.

## Two lock kinds

- **spinlocks** (`kernel/lock/spinlock.c`): interrupts-off
  acquire; never hold across anything that sleeps (disk I/O,
  `sleep()`, kmalloc of the sleeping kind).
- **sleeplocks** (`kernel/lock/sleeplock.c`): block instead of
  spinning; held across I/O. Users: bcache buffer locks, file
  `flock`, ext4 blockdev/mountpoint locks.

## Inventory (what exists, roughly by layer)

| Lock | Protects |
|---|---|
| `kmem.lock` | the page freelist (`mm/kalloc.c`) |
| slab cache locks | the kmalloc size classes |
| `p->lock` | proc slot state, pid list/hash |
| `wait_lock` | waitpid/exit reaping |
| `pid_bm_lock`, `pid_hash_lock` | pid bitmap, pid hash |
| `t->lock` | TCB state, sleeping registration |
| `sig_pending.siglock` | the pending-signal queue |
| thread-group lock | thread group membership |
| `mm->lock` | VMA list + mm fields (sz, pagetable ops) |
| `pr.lock` | printf output |
| bcache locks | buffer headers |
| ftable / fd-table locks | fd allocation, refcounts |
| `pipe->lock`, socket locks, `ppoll_lock` | per-IPC object |
| `tickslock`, `itimer_lock`, `timeout_lock` | time |
| `vfs_mount_table` | mount points |
| `futex_hashtable.lock` + per-bucket `fp->lock` | futex queues |
| virtio disk lock | the queue window (`vt_select` under it) |

## Rules (each one is a scar)

### R1. Signal sends: never under t->lock
`thread_send_signal()` must be called WITHOUT `t->lock` held. The
killer (`kill` -> `proc_sendsignal_all_thread`) held `t_cur->lock`
and took the target's siglock inside; the target held its siglock
and took `t->lock` in `thread_sleep` -- classic AB-BA, both cpus
spinning with interrupts off. The siglock alone serializes the
queue. (FIXES b22, race 1.)

### R2. thread_sleep: the Dekker pairing
A signaller must store the pending count BEFORE acquiring
`t->lock`; `thread_sleep()` re-checks `t->pending_cnt` AFTER the
SLEEPING registration, under `t->lock`. Either the sleeper sees
the count, or the signaller saw TCB_SLEEPING and wakes it. Break
the pairing and un-timeout sleeps (pipes, sleeplocks) hang forever
with a signal already pending. (FIXES b22, race 2.)

### R3. Never queue a RUNNING on-cpu thread
The only code that moves a thread to RUNNING is the scheduler's
pop handoff on THAT cpu. `tcb_q_change_state(TCB_RUNNING)`
elsewhere pushes the on-cpu thread into a state queue and a second
cpu dispatches it too: double-run, corrupted contexts, kerneltrap
page faults at user PCs. (FIXES b22, race 2's abort path.)

### R4. No sleeping under mm->lock
`mm->lock` is a spinlock guarding the VMA list and mm fields.
Page teardown with file I/O (filewrite/shmem_put/fileclose) runs
OUTSIDE it -- the unmap paths collect dead VMAs under the lock,
then do page cleanup after release (`do_munmap`'s "page cleanup
outside the lock" loop). growproc DOES hold mm->lock across its
whole read-modify-write, because nothing under it sleeps (b23).

### R5. No printf under kmem.lock
`printf` takes `pr.lock` and can be reached from interrupt
contexts; holding `kmem.lock` while printing re-enters the
allocator path on the same cpu. Snapshot the data under the lock,
print after release (with push_off if needed).

### R6. Shootdown/stop-the-world waits are bounded
`mm_tlb_shootdown`/`mm_tlb_stop_world` spin for the remote ack
only a bounded count, then warn once and proceed (the lazy
`(mmid, tlb_gen)` check at the target's next trap is the backstop).
An unbounded wait deadlocks: two cpus shooting at each other while
both hold their own locks resolve via the timeout. (FIXES b24.)

### R7. The world-stopper takes no locks
While the world is stopped (b25 ASID reclaim) the reclaimer is
the only running cpu and must take NO locks -- a parked cpu might
hold any lock it was interrupted under. The reclaim walks the
frozen proc table lock-free. Corollary: a parked cpu can never
hold `asid_lock` (parking happens only inside the reclaim, and
only one reclaimer runs). (FIXES b25.)

### R8. cpuid() with interrupts off
`cpuid()` is only stable with interrupts disabled (preemption
would move you). Use `push_off()`/`pop_off()` (they nest) -- the
pattern `mm_tlb_shootdown` uses.

### R9. Timer: only the boot cpu advances `ticks`
Every cpu preempts user code, but only the boot cpu runs the
global tick advance -- otherwise timeouts fire at NCPU-x rate
(loongarch b16: futex timeouts elapsed at 2x).

## Review checklist for new code

- Does any path acquire two locks in the opposite order to an
  existing path? (grep for the inner lock name.)
- Is anything sleepy (I/O, kmalloc-sleep, sleep) under a
  spinlock?
- Is a wait on another cpu bounded, with a lazy backstop?
- printf under a lock? Snapshot and print outside.
