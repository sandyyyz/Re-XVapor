#ifndef __PARAM_H
#define __PARAM_H

#define NPROC        64  // maximum number of processes (fits the
                         // KSTACK() slots reserved below TRAMPOLINE,
                         // which are sized by NTHREADS + 1)
#define NCPU          8  // maximum number of CPUs
#define NOFILE       256  // open files per process
#define NFILE       1024  // open files per system
#define NDEV         10  // maximum major device number
#define ROOTDEV       1  // device number of file system root disk
#define BLOCKMAJOR   1  // major number of block device
#define MAXARG       512  // max exec arguments
/* busybox re-execs applets with the inherited environment plus its own
 * variables (PWD, SHLVL, ...), which easily exceeds 8 entries; the old
 * limit made every external command fail with EPERM */
#define MAXENV       64  // max exec environment variables
#define MAXOPBLOCKS  10  // max # of blocks any FS op writes
#define LOGSIZE      (MAXOPBLOCKS*3)  // max data blocks in on-disk log
#define NBUF         64  // size of disk block cache (batched blockdev pins up to 8/request)
#define FSSIZE       2000  // size of file system in blocks
#define MAXPATH      256   // maximum file path name

#define NPROCID     (1 << 16) // maximum number of process IDs
#define NPROC_GROUP  64 // maximum number of process groups

#define NTHREADS_PER_PROC 4
/* NTHREADS is deliberately decoupled from NPROC: it sizes both the
 * tcb pool and the KSTACK() slot reservation below TRAMPOLINE
 * (BRKTOP = KSTACK(NTHREADS + 1)). 128 slots give multithreaded
 * mixes headroom (NTHREADS_PER_PROC=4: 32 procs x 4 threads) beyond
 * the 1-thread-per-proc NPROC=64 case; the cost is ~33MB of kernel
 * VA below TRAMPOLINE on riscv (thread_mapstacks eagerly kzallocs
 * 64 pages per slot at boot) and 32MB of permanent physical on both
 * arches (riscv eager, loongarch's b11 boot pool) out of ~510MB.
 * The kstack pool can never be the binding constraint: every tcb
 * holds at most one stack, every abandon path (free_thread ->
 * arch_thread_tf_free) returns it, so pool size == tcb cap by
 * construction and on-demand growth would be dead code. */
#define NTHREADS 128

#define INT_MAX 2147483647 // maximum value for int

#endif
