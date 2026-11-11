#ifndef __ATOMIC_H
#define __ATOMIC_H

#include "types.h"

typedef struct {
    volatile int counter;
} atomic_t;

// 初始化
#define ATOMIC_INITIALIZER \
    { 0 }
#define ATOMIC_INIT(i) \
    { (i) }

// 原子读取
/* #define WRITE_ONCE(var, val) \
     (*((volatile typeof(val) *)(&(var))) = (val)) */
#define WRITE_ONCE(var, val)          \
    do {                              \
        union {                       \
            volatile typeof(val) tmp; \
            typeof(var) result;       \
        } u = {.tmp = (val)};         \
        (var) = u.result;             \
    } while (0)
#define READ_ONCE(var) (*((volatile typeof(var) *)(&(var))))

// 原子性的读和设置
#define atomic_read(v) READ_ONCE((v)->counter)
#define atomic_set(v, i) WRITE_ONCE(((v)->counter), (i))
// #define atomic_set(v, i)

/*
 * NOTE: these return the OLD value (fetch-and-add semantics), like
 * C11 atomic_fetch_add. They were previously called atomic_*_return,
 * which in Linux means "return the NEW value" -- a trap for anyone
 * writing new code against the familiar API. Every existing call site
 * has been audited for old-value semantics.
 */
static inline int atomic_fetch_inc(atomic_t *v) {
    return __sync_fetch_and_add(&v->counter, 1);
}

static inline int atomic_fetch_dec(atomic_t *v) {
    return __sync_fetch_and_sub(&v->counter, 1);
}

static inline int atomic_fetch_add(atomic_t *v, int i) {
    return __sync_fetch_and_add(&v->counter, i);
}

static inline int atomic_fetch_sub(atomic_t *v, int i) {
    return __sync_fetch_and_sub(&v->counter, i);
}

#endif