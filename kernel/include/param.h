#ifndef __PARAM_H
#define __PARAM_H

#define NPROC        64  // maximum number of processes (fits the
                         // KSTACK() slots reserved below TRAMPOLINE,
                         // which are sized by NTHREADS + 1)
#define NCPU          8  // maximum number of CPUs
#define NOFILE       256  // open files per process
#define NFILE       1024  // open files per system
#define NINODE       128 // maximum number of active i-nodes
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
#define MAXVFSSIZE   4  // size of file system in blocks
#define MAXBDEV       4  // maximum numbers of block devices

#define NPROCID     (1 << 16) // maximum number of process IDs
#define NPROC_GROUP  64 // maximum number of process groups

#define ROOTFSTYPE  "ext4"
#define NTHREADS_PER_PROC 4
/* NTHREADS is deliberately decoupled from NPROC: it sizes both the
 * tcb pool and the KSTACK() slot reservation below TRAMPOLINE
 * (BRKTOP = KSTACK(NTHREADS + 1)), so raising it costs ~65 pages of
 * kernel-stack VA per slot. 64 slots support 64 concurrent processes
 * with one kernel thread each, or fewer processes with more threads. */
#define NTHREADS 64

#define INT_MAX 2147483647 // maximum value for int
#define INT_MIN (-INT_MAX - 1) // minimum value for int

#endif
