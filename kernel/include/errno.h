#ifndef __ERRNO_H
#define __ERRNO_H

// io error
#ifndef EPERM
#define EPERM 1      /* Operation not permitted */
#endif

#ifndef ENOENT
#define ENOENT 2     /* No such file or directory */
#endif

#ifndef EIO
#define EIO 5        /* I/O error */
#endif

#ifndef ENXIO
#define ENXIO 6      /* No such device or address */
#endif

#ifndef E2BIG
#define E2BIG 7      /* Argument list too long */
#endif

#ifndef ENOMEM
#define ENOMEM 12    /* Out of memory */
#endif

#ifndef EACCES
#define EACCES 13    /* Permission denied */
#endif

#ifndef EFAULT
#define EFAULT 14    /* Bad address */
#endif

#ifndef EEXIST
#define EEXIST 17    /* File exists */
#endif

#ifndef ENODEV
#define ENODEV 19    /* No such device */
#endif

#ifndef ENOTDIR
#define ENOTDIR 20   /* Not a directory */
#endif

#ifndef EISDIR
#define EISDIR 21    /* Is a directory */
#endif

#ifndef EINVAL
#define EINVAL 22    /* Invalid argument */
#endif

#ifndef EFBIG
#define EFBIG 27     /* File too large */
#endif

#ifndef ENOSPC
#define ENOSPC 28    /* No space left on device */
#endif

#ifndef EROFS
#define EROFS 30     /* Read-only file system */
#endif

#ifndef EMLINK
#define EMLINK 31    /* Too many links */
#endif

#ifndef ERANGE
#define ERANGE 34    /* Math result not representable */
#endif

#ifndef ENOTEMPTY
#define ENOTEMPTY 39 /* Directory not empty */
#endif

#ifndef ENODATA
#define ENODATA 61   /* No data available */
#endif

#ifndef ENOTSUP
#define ENOTSUP 95   /* Not supported */
#endif

/* error-base */

#define	EPERM		 1	/* Operation not permitted */
#define	ENOENT		 2	/* No such file or directory */
#define	ESRCH		 3	/* No such process */
#define	EINTR		 4	/* Interrupted system call */
#define	EIO		 5	/* I/O error */
#define	ENXIO		 6	/* No such device or address */
#define	E2BIG		 7	/* Argument list too long */
#define	ENOEXEC		 8	/* Exec format error */
#define	EBADF		 9	/* Bad file number */
#define	ECHILD		10	/* No child processes */
#define	EAGAIN		11	/* Try again */
#ifndef ENOSYS
#define	ENOSYS		38	/* Function not implemented */
#endif
#define	ENOMEM		12	/* Out of memory */
#define	EACCES		13	/* Permission denied */
#define	EFAULT		14	/* Bad address */
#define	ENOTBLK		15	/* Block device required */
#define	EBUSY		16	/* Device or resource busy */
#define	EEXIST		17	/* File exists */
#define	EXDEV		18	/* Cross-device link */
#define	ENODEV		19	/* No such device */
#define	ENOTDIR		20	/* Not a directory */
#define	EISDIR		21	/* Is a directory */
#define	EINVAL		22	/* Invalid argument */
#define	ENFILE		23	/* File table overflow */
#define	EMFILE		24	/* Too many open files */
#define	ENOTTY		25	/* Not a typewriter */
#define	ETXTBSY		26	/* Text file busy */
#define	EFBIG		27	/* File too large */
#define	ENOSPC		28	/* No space left on device */
#define	ESPIPE		29	/* Illegal seek */
#define	EROFS		30	/* Read-only file system */
#define	EMLINK		31	/* Too many links */
#define	EPIPE		32	/* Broken pipe */
#define	EDOM		33	/* Math argument out of domain of func */
#define	ERANGE		34	/* Math result not representable */

/* socket errors (Linux asm-generic values, used by the loopback
 * AF_INET stack) */
#ifndef EAGAIN
#define EAGAIN		11	/* Try again */
#endif
#ifndef ENOMEM
#define ENOMEM		12	/* Out of memory */
#endif
#ifndef ECONNREFUSED
#define ECONNREFUSED	111	/* Connection refused */
#endif
#ifndef EADDRINUSE
#define EADDRINUSE	98	/* Address already in use */
#endif
#ifndef EADDRNOTAVAIL
#define EADDRNOTAVAIL	99	/* Cannot assign requested address */
#endif
#ifndef ENOTCONN
#define ENOTCONN	107	/* Transport endpoint is not connected */
#endif
#ifndef EISCONN
#define EISCONN		106	/* Transport endpoint is already connected */
#endif
#ifndef EAFNOSUPPORT
#define EAFNOSUPPORT	97	/* Address family not supported */
#endif
#ifndef ENETUNREACH
#define ENETUNREACH	101	/* Network is unreachable */
#endif
#ifndef EDESTADDRREQ
#define EDESTADDRREQ	89	/* Destination address required */
#endif
#ifndef EMSGSIZE
#define EMSGSIZE	90	/* Message too long */
#endif
#ifndef EPROTONOSUPPORT
#define EPROTONOSUPPORT	93	/* Protocol not supported */
#endif
#ifndef ENOPROTOOPT
#define ENOPROTOOPT	92	/* Protocol not available */
#endif
#ifndef EOPNOTSUPP
#define EOPNOTSUPP	95	/* Operation not supported */
#endif
#ifndef ENOTSOCK
#define ENOTSOCK	88	/* Socket operation on non-socket */
#endif


#endif