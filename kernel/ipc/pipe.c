#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "spinlock.h"
#include "proc.h"
#include "sleeplock.h"
#include "file.h"
#include "debug.h"
#include "poll.h"

#define PIPESIZE 512

struct pipe {
  struct spinlock lock;
  char data[PIPESIZE];
  uint nread;     // number of bytes read
  uint nwrite;    // number of bytes written
  int readopen;   // read fd is still open
  int writeopen;  // write fd is still open
};

int
pipealloc(struct file **f0, struct file **f1)
{
  struct pipe *pi;

  pi = 0;
  *f0 = *f1 = 0;
  if((*f0 = filealloc()) == 0 || (*f1 = filealloc()) == 0)
    goto bad;
  if((pi = (struct pipe*)kalloc()) == 0)
    goto bad;
  pi->readopen = 1;
  pi->writeopen = 1;
  pi->nwrite = 0;
  pi->nread = 0;
  initlock(&pi->lock, "pipe");
  (*f0)->type = FD_PIPE;
  // (*f0)->readable = 1;
  // (*f0)->writable = 0;
  SET_READABLE((*f0)->flags);
  UNSET_WRITABLE((*f0)->flags);
  (*f0)->pipe = pi;
  (*f1)->type = FD_PIPE;
  // (*f1)->readable = 0;
  // (*f1)->writable = 1;
  UNSET_READABLE((*f1)->flags);
  SET_WRITABLE((*f1)->flags);
  (*f1)->pipe = pi;
  return 0;

 bad:
  if(pi)
    kfree((char*)pi);
  if(*f0)
    fileclose(*f0, 0);
  if(*f1)
    fileclose(*f1, 0);
  return -1;
}

/* ---- socketpair(AF_UNIX, SOCK_STREAM) ------------------------------
 * A full-duplex stream socket pair built from two pipes
 * cross-connected: fd0 writes into pipe A and reads from pipe B;
 * fd1 writes into B and reads from A. Each socket file keeps its
 * WRITE pipe in f->pipe and its READ pipe in f->private_data (an
 * FD_SOCKET file has no fops, so private_data is free; fileclose
 * detaches it before the fops->close path). Closing one end drops
 * one write ref on its f->pipe and one read ref on the peer pipe:
 * the survivor's reads see EOF (writeopen == 0) and its writes fail
 * (readopen == 0) -- POLLHUP/POLLERR semantics. */

static struct pipe*
sockpipe_new(void)
{
  struct pipe *pi;

  if((pi = (struct pipe*)kalloc()) == 0)
    return 0;
  pi->readopen = 1;
  pi->writeopen = 1;
  pi->nread = 0;
  pi->nwrite = 0;
  initlock(&pi->lock, "sockpipe");
  return pi;
}

int
sockpairalloc(struct file **f0, struct file **f1)
{
  struct pipe *pa, *pb;

  *f0 = *f1 = 0;
  if((pa = sockpipe_new()) == 0)
    return -1;
  if((pb = sockpipe_new()) == 0){
    kfree((char*)pa);
    return -1;
  }
  if((*f0 = filealloc()) == 0 || (*f1 = filealloc()) == 0)
    goto bad;
  (*f0)->type = FD_SOCKET;
  SET_READABLE((*f0)->flags);
  SET_WRITABLE((*f0)->flags);
  (*f0)->pipe = pa;           /* fd0 -> fd1 direction */
  (*f0)->private_data = pb;   /* fd1 -> fd0 direction */
  (*f1)->type = FD_SOCKET;
  SET_READABLE((*f1)->flags);
  SET_WRITABLE((*f1)->flags);
  (*f1)->pipe = pb;           /* fd1 -> fd0 direction */
  (*f1)->private_data = pa;   /* fd0 -> fd1 direction */
  return 0;

 bad:
  if(*f0)
    fileclose(*f0, 0);
  if(*f1)
    fileclose(*f1, 0);
  kfree((char*)pa);
  kfree((char*)pb);
  return -1;
}

void
pipeclose(struct pipe *pi, int writable)
{
  acquire(&pi->lock);
  if(writable){
    pi->writeopen = 0;
    thread_wakeup_chan(&pi->nread);
  } else {
    pi->readopen = 0;
    thread_wakeup_chan(&pi->nwrite);
  }
  poll_wake(); /* fd set state changed: wake ppoll sleepers */
  if(pi->readopen == 0 && pi->writeopen == 0){
    release(&pi->lock);
    kfree((char*)pi);
  } else
    release(&pi->lock);
}

/* ppoll(2) readiness for one end of a pipe: call with pi->lock NOT
 * held. Always-reportable bits (POLLERR/POLLHUP) pass through even
 * when not requested, as in poll(2). */
int
pipeready(struct pipe *pi, short events)
{
  short re = 0;

  acquire(&pi->lock);
  if(pi->nread < pi->nwrite)
    re |= POLLIN | POLLRDNORM;
  if(pi->nwrite < pi->nread + PIPESIZE)
    re |= POLLOUT | POLLWRNORM;
  if(pi->writeopen == 0)
    re |= POLLHUP;  /* read end: no writers left */
  if(pi->readopen == 0)
    re |= POLLERR;  /* write end: no readers left */
  release(&pi->lock);

  return re & (events | POLLERR | POLLHUP | POLLNVAL);
}

int
pipewrite(struct pipe *pi, int user_src, uint64 addr, int n)
{
  int i = 0;
  struct proc *pr = myproc();

  acquire(&pi->lock);
  while(i < n){
    if(pi->readopen == 0 || proc_killed(pr)){
      release(&pi->lock);
      return -1;
    }
    if(pi->nwrite == pi->nread + PIPESIZE){ //DOC: pipewrite-full
      thread_wakeup_chan(&pi->nread);
      thread_sleep(&pi->nwrite, &pi->lock, NULL);
    } else {
      char ch;
      if(either_copyin(&ch, user_src, addr + i, 1) == -1)
        break;
      pi->data[pi->nwrite++ % PIPESIZE] = ch;
      i++;
    }
  }
  thread_wakeup_chan(&pi->nread);
  poll_wake(); /* new data: wake ppoll sleepers */
  release(&pi->lock);

  return i;
}

int
piperead(struct pipe *pi, int user_dst, uint64 addr, int n)
{
  int i;
  struct proc *pr = myproc();
  char ch;

  acquire(&pi->lock);
  while(pi->nread == pi->nwrite && pi->writeopen){  //DOC: pipe-empty
    if(proc_killed(pr)){
      release(&pi->lock);
      return -1;
    }
    thread_sleep(&pi->nread, &pi->lock, NULL); //DOC: piperead-sleep
  }
  for(i = 0; i < n; i++){  //DOC: piperead-copy
    if(pi->nread == pi->nwrite)
      break;
    ch = pi->data[pi->nread++ % PIPESIZE];
    if(either_copyout(user_dst, addr + i, &ch, 1) == -1)
      break;
  }
  thread_wakeup_chan(&pi->nwrite);  //DOC: piperead-wakeup
  poll_wake(); /* free space: wake ppoll sleepers */
  release(&pi->lock);
  return i;
}
