#include "types.h"
#include "defs.h"
#include "debug.h"
#include "futex.h"
#include "proc.h"
#include "hash.h"
#include "spinlock.h"
#include "sched.h"

extern uint ticks;
extern struct spinlock tickslock;
extern struct spinlock timeout_lock;

static uint64 __futex_hash_key(void *key);
static struct futex_hash_node *__futex_hash_lookup(struct hash_table *table, void *key);
static int __futex_hash_insert(struct hash_table *table, void *fhnp);
static struct futex_hash_node *__futex_hash_delete(struct hash_table *table, void *uaddr);
static int futex_wait(uint64 uaddr, uint32 val, __nullable __kernel_space const struct timespec *timeout);

struct hash_table futex_hashtable = {
    .size = FUTEX_NUM,
};

static struct hash_table_operation futex_hash_table_op = {
    .hash_key = __futex_hash_key,
};

void futex_hash_init() {
    initlock(&futex_hashtable.lock, "futex hashtable");
    hash_table_entry_init(&futex_hashtable);
    futex_hashtable.op = &futex_hash_table_op;
}

static uint64 __futex_hash_key(void *key){
    return (uint64) key; 
}

/**
 * @brief lookup a futex hash node in the hash table.
 * 
 * @param table hash table
 * @param key key to lookup, here is the user address of futex
 * @return pointer to the futex hash node if found, otherwise NULL.
 * @attention call with holding the lock of hash table.
 */
static struct futex_hash_node *__futex_hash_lookup(struct hash_table *table, void *key) {
    uint64 uaddr = (uint64) key;
    struct hash_entry *entry = hash_get_entry(table, key);
    if (entry == NULL) {
        return NULL;
    }

    struct futex_hash_node *pos, *n;
    list_for_each_entry_safe(pos, n, &entry->list, futex_hash_list_node) {
        if (pos->uaddr == uaddr) {
            return pos;
        }
    }
    return NULL;
}

/**
 * @brief insert a futex hash node into the hash table.
 * 
 * @param table hash table 
 * @param fhnp futex hash node pointer, which contains the user address and futex pointer
 * @attention remember to hold the hash table lock before calling this function.And it willreturn with holding the lock of hash table.
 * @return 0 on success, -1 on failure (if the futex hash node already exists).
 */
static int __futex_hash_insert(struct hash_table *table, void *fhnp) {
    struct futex_hash_node *fhn = (struct futex_hash_node *) fhnp;
    uint64 uaddr = fhn->uaddr;
    struct futex_hash_node *old = __futex_hash_lookup(table, (void *) uaddr);
    if (old != NULL) {
        // same futex hash node exists
        return -1;
    }
    // here we can be sure that we're holding the lock
    struct hash_entry *entry = hash_get_entry(table, (void *) uaddr);
    if (entry == NULL) {
        return -1;
    }
    INIT_LIST_HEAD(&fhn->futex_hash_list_node);
    list_add_tail(&fhn->futex_hash_list_node, &entry->list);

    return 0;
}

/**
 * @brief unlink a futex hash node from the hash table (without freeing).
 *
 * @param table hash table
 * @param uaddr user address of futex
 * @return the unlinked futex hash node, or NULL if not found.
 * @attention call with holding the hash table lock.
 */
static struct futex_hash_node *__futex_hash_delete(struct hash_table *table, void *uaddr) {
    struct futex_hash_node *fhn = __futex_hash_lookup(table, uaddr);
    if (fhn == NULL) {
        return NULL;
    }
    list_del(&fhn->futex_hash_list_node);
    return fhn;
}

static void futex_init(struct futex *fp, char *name) {
    initlock(&fp->lock, name);
    queue_init(&fp->waiting_queue, name, TCB_WAIT_QUEUE);
    fp->refs = 0;
}

/**
 * @brief drop one reference of the futex; free it when the last one is gone.
 *
 * @param fp the futex whose reference is dropped
 * @param uaddr user address of the futex (used to locate the hash node)
 * @attention call with the hash table lock held. The caller must own a
 *            reference (fp->refs > 0).
 */
static void futex_put(struct futex *fp, uint64 uaddr) {
    fp->refs--;
    if (fp->refs > 0)
        return;

    struct futex_hash_node *fhn = __futex_hash_delete(&futex_hashtable, (void *) uaddr);
    if (fhn == NULL)
        panic("futex_put: futex not in hash table");
    if (fhn->fp != fp)
        panic("futex_put: hash node mismatch");
    kfree(fhn);
    kfree(fp);
}

/**
 * @brief is the futex operation a wait operation?
 * 
 * @param futex_op futex operation code
 * @return if the futex operation is a wait operation, need a timeout
 */
int futex_need_timeout(int futex_op) {
    futex_op &= FUTEX_CMD_MASK;
    return (futex_op == FUTEX_WAIT || futex_op == FUTEX_WAIT_BITSET ||
            futex_op == FUTEX_WAIT_REQUEUE_PI || futex_op == FUTEX_LOCK_PI ||
            futex_op == FUTEX_LOCK_PI2);
}

int do_futex(uint64 uaddr, int futex_op, uint32 val, __nullable __kernel_space const struct timespec *timeout, uint32 val2, uint64 uaddr2, uint32 val3) {
    int ret = -1;

    /* normalize the flag bits away (FUTEX_PRIVATE_FLAG selects the
     * same code path here -- no shared-across-processes tables are
     * kept apart; FUTEX_CLOCK_REALTIME only changes the clock the
     * absolute timeout refers to, and untimed callers pass NULL) so
     * glibc's FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME|PRIVATE join
     * path (pthread_join) is handled instead of failing with an
     * unknown-op error that makes glibc abort */
    switch(futex_op & ~(FUTEX_PRIVATE_FLAG | FUTEX_CLOCK_REALTIME)) {
        case FUTEX_WAIT:
        // case FUTEX_WAIT_REQUEUE_PI:
        case FUTEX_WAIT_BITSET:
            ret = futex_wait(uaddr, val, timeout);
            break;
        case FUTEX_WAKE:
            ret = futex_wake(uaddr, val);
            break;
        // case FUTEX_REQUEUE:
        //     ret = futex_requeue(uaddr, val, uaddr2, val2);
        //     break;
        // case FUTEX_CMP_REQUEUE:
        //     ret = futex_cmp_requeue(uaddr, val, uaddr2, val2, val3);
        //     break;
        // case FUTEX_WAKE_OP:
        //     ret = futex_wake_op(uaddr, val, uaddr2, val2, val3);
        //     break;
        // case FUTEX_LOCK_PI:
        //     ret = futex_lock_pi(uaddr);
        //     break;
        // case FUTEX_UNLOCK_PI:
        //     ret = futex_unlock_pi(uaddr);
        //     break;
        // case FUTEX_TRYLOCK_PI:
        //     ret = futex_trylock_pi(uaddr);
        //     break;
        default:
            Warn("sys_futex: unknown futex operation %d\n", futex_op);
    }
    if (ret < 0) {
#ifdef __DEBUG_DO_FUTEX
        Warn("sys_futex: futex operation %d failed on address %p with value %d\n", futex_op, (void *)uaddr, val);
#endif
    }
    return ret;
}

/**
 * @brief wait on a futex at the user address uaddr until the value at uaddr changes.
 *
 * Lock ordering (global, do not violate):
 *   t->lock  ->  futex_hashtable.lock  ->  (queue ops on fp->waiting_queue)
 * futex_wake never holds the hash lock while acquiring t->lock, so no
 * deadlock cycle is possible between waiters and wakers.
 *
 * @param uaddr user address
 * @param val val to wait for
 * @param timeout timeout of the wait operation, if NULL, wait indefinitely
 * @return 0 on success, -1 on failure.
 */
static int futex_wait(uint64 uaddr, uint32 val, __nullable __kernel_space const struct timespec *timeout) {
    uint32 uval = 0;
    struct proc *p = myproc();
    struct tcb *t = mythread();
    struct futex *fp = NULL;
    uint tmo = 0;

    /* compute the deadline BEFORE taking t->lock: get_timeout_ticks()
     * acquires tickslock, and clockintr holds tickslock while acquiring
     * t->lock (thread_wakeup_chan), so taking them in the reverse order
     * can deadlock across harts. */
    if (timeout)
        tmo = get_timeout_ticks(timeout);

    acquire(&t->lock);
    acquire(&futex_hashtable.lock);

    /* re-verify the value under the hash lock: a concurrent futex_wake
     * holds this lock while popping waiters, so a wake can no longer slip
     * in between the value check and the enqueue (lost wakeup). */
    if (copyin(p->mm.pagetable, (char *) &uval, uaddr, sizeof(uval)) < 0) {
        release(&futex_hashtable.lock);
        release(&t->lock);
        Warn("futex_wait: failed to read value from user address %p\n", (void *) uaddr);
        return -1;
    }
    if (uval != val) {
        /* the value has changed, no need to wait. Returning 0 here
         * broke futex loops (they retry on EAGAIN/EWOULDBLOCK --
         * same value on Linux -- but a bogus success makes them
         * proceed as if the value matched) */
        release(&futex_hashtable.lock);
        release(&t->lock);
        return -EAGAIN; /* EWOULDBLOCK */
    }

    struct futex_hash_node *fhn = __futex_hash_lookup(&futex_hashtable, (void *) uaddr);
    fp = (fhn != NULL) ? fhn->fp : NULL;
    if (fp == NULL) {
        /* create the futex on first wait */
        fp = kmalloc(sizeof(struct futex));
        if (fp == NULL) {
            release(&futex_hashtable.lock);
            release(&t->lock);
            Warn("futex_wait: no free space for futex\n");
            return -1;
        }
        futex_init(fp, "futex");

        struct futex_hash_node *fhn = kmalloc(sizeof(struct futex_hash_node));
        if (fhn == NULL) {
            kfree(fp);
            release(&futex_hashtable.lock);
            release(&t->lock);
            Warn("futex_wait: no free space for futex hash node\n");
            return -1;
        }
        fhn->uaddr = uaddr;
        fhn->fp = fp;
        if (__futex_hash_insert(&futex_hashtable, (void *) fhn) < 0) {
            /* someone else created it first: use theirs */
            struct futex_hash_node *existing = __futex_hash_lookup(&futex_hashtable, (void *) uaddr);
            if (existing == NULL)
                panic("futex_wait: insert failed but lookup empty");
            kfree(fhn);
            fp = existing->fp;
        }
    }

    /* take a reference and enqueue (we hold the hash lock) */
    fp->refs++;
    queue_push_back(&fp->waiting_queue, t);
    t->wait_chan_entry = &fp->waiting_queue;
    if (tmo)
        t->timeout = tmo;
    tcb_q_change_state(t, TCB_SLEEPING);
#ifdef __DEBUG_FUTEX_WAIT
    Log("futex_wait: thread %d waiting on futex at address %p with value %d, timeout %d ticks\n", t->tid, (void *) uaddr, val, t->timeout);
#endif
    release(&futex_hashtable.lock);
    thread_sched();
#ifdef __DEBUG_FUTEX_WAIT
    Log("futex_wait: thread %d woke up from futex wait on address %p\n", t->tid, (void *) uaddr);
#endif

    /* Woken: either by futex_wake (already popped from the queue) or by
     * the timeout machinery (still linked in the queue). Remove ourselves
     * in the latter case, and drop our reference in both cases. */
    fp = container_of(t->wait_chan_entry, struct futex, waiting_queue);
    t->wait_chan_entry = NULL;
    t->timeout = 0; // reset timeout

    acquire(&futex_hashtable.lock);
    if (!list_empty(&t->wait_list)) {
        /* timed out (or otherwise woken while still queued): unlink self */
        queue_remove(t, TCB_WAIT_QUEUE);
    }
    futex_put(fp, uaddr);
    release(&futex_hashtable.lock);

    release(&t->lock);
    return 0;
}

/**
 * @brief wakes at most nr_wake of the waiters that are waiting on the futex at the user address uaddr.
 *
 * @param uaddr user address of futex
 * @param nr_wake number of waiters to wake up
 * @return the number of waiters that were woken up, or 0 if no waiters were waiting.
 */
int futex_wake(uint64 uaddr, int nr_wake) {
    struct tcb *t = NULL;
    struct futex *fp = NULL;
    int ret = 0;
#ifdef __DEBUG_FUTEX_WAKE
    Log("futex_wake: waking up at most %d waiters on futex at address %p\n", nr_wake, (void *) uaddr);
#endif
    while (ret < nr_wake) {
        acquire(&futex_hashtable.lock);
        struct futex_hash_node *fhn = __futex_hash_lookup(&futex_hashtable, (void *) uaddr);
        if (fhn == NULL) {
            release(&futex_hashtable.lock);
            break;
        }
        fp = fhn->fp;
        t = queue_pop(&fp->waiting_queue, 1); /* we hold the hash lock */
        release(&futex_hashtable.lock);
        if (t == NULL)
            break;

        /* NOTE: t->lock is acquired WITHOUT holding the hash lock, so a
         * concurrent waiter in its post-wakeup path (holding t->lock and
         * waiting for the hash lock) can always make progress. */
        acquire(&t->lock);
        if (t->state == TCB_SLEEPING) {
            tcb_q_change_state(t, TCB_RUNNABLE);
        }
        /* the thread was popped: its own post-wakeup path will notice the
         * empty wait_list and simply drop its reference */
        release(&t->lock);
        ret++;
    }
    return ret;
}
