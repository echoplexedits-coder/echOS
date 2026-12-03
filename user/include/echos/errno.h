/*
 * EchOS — user-space error numbers and errno.
 *
 * A syscall returns a value >= 0 on success and -errno on failure (see
 * <echos/abi.h>). The wrappers in <echos/unistd.h> translate that into the
 * traditional C convention: -1 with `errno` set. Both forms are documented so
 * a program may use whichever it prefers, as long as it checks one of them.
 */
#ifndef ECHOS_USER_ERRNO_H
#define ECHOS_USER_ERRNO_H

#include <echos/abi.h>

#define EPERM   ECHOS_EPERM
#define ENOENT  ECHOS_ENOENT
#define EIO     ECHOS_EIO
#define E2BIG   ECHOS_E2BIG
#define ENOEXEC ECHOS_ENOEXEC
#define EBADF   ECHOS_EBADF
#define ECHILD  ECHOS_ECHILD
#define EAGAIN  ECHOS_EAGAIN
#define ENOMEM  ECHOS_ENOMEM
#define EFAULT  ECHOS_EFAULT
#define ENOTDIR ECHOS_ENOTDIR
#define EISDIR  ECHOS_EISDIR
#define EINVAL  ECHOS_EINVAL
#define EPIPE   ECHOS_EPIPE
#define ENOSYS  ECHOS_ENOSYS
#define ESRCH   ECHOS_ESRCH
#define ENOTSUP ECHOS_ENOTSUP
#define EEXIST  ECHOS_EEXIST
#define ENOTEMPTY ECHOS_ENOTEMPTY
#define EXDEV   ECHOS_EXDEV
#define EBUSY   ECHOS_EBUSY
#define EPROTO  ECHOS_EPROTO
#define ETIMEDOUT ECHOS_ETIMEDOUT

/* Last error of this process, set by the wrappers in <echos/unistd.h>. */
extern int errno;

#endif /* ECHOS_USER_ERRNO_H */
