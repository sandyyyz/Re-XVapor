#ifndef __POLL_H
#define __POLL_H

/* poll(2)/ppoll(2) event bits - the values Linux/glibc userland uses */
#define POLLIN    0x0001  /* readable */
#define POLLPRI   0x0002  /* priority readable (unused) */
#define POLLOUT   0x0004  /* writable */
#define POLLERR   0x0008  /* error (always reported) */
#define POLLHUP   0x0010  /* hung up (always reported) */
#define POLLNVAL  0x0020  /* invalid fd (always reported) */
#define POLLRDNORM 0x0040 /* normal data readable */
#define POLLWRNORM 0x0100 /* normal data writable */

/* user-visible struct pollfd layout */
struct kpollfd {
    int fd;
    short events;
    short revents;
};

#endif
