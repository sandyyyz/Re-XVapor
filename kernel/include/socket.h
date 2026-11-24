#ifndef _SOCKET_H
#define _SOCKET_H

/* Linux/glibc ABI values: used to validate socketpair(2)/socket(2)
 * arguments */
#define AF_UNIX     1
#define AF_INET     2
#define SOCK_STREAM 1
#define SOCK_DGRAM  2

/* kernel-side sockaddr_in (16 bytes, as on glibc riscv64) */
struct ksockaddr_in {
  uint16_t family;      /* AF_INET */
  uint16_t port;        /* network byte order */
  uint32_t addr;        /* network byte order */
  uint8_t zero[8];
};

#define SOL_SOCKET     1
#define SO_REUSEADDR   2
#define SO_TYPE        3
#define SO_ERROR       4
#define SO_SNDBUF      7
#define SO_RCVBUF      8
#define SO_KEEPALIVE   9
#define IPPROTO_TCP    6
#define IPPROTO_UDP    17
#define TCP_NODELAY    1
#define SHUT_RD        0
#define SHUT_WR        1
#define SHUT_RDWR      2
#define INADDR_ANY     0
/* 127.0.0.1 as the CPU loads the on-wire bytes: sin_addr memory
 * holds 7f 00 00 01, a little-endian uint32 load yields 0x0100007f.
 * All kernel-side addr comparisons/stores use this raw value. */
#define INADDR_LOOPBACK 0x0100007f

#endif /* _SOCKET_H */
