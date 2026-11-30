/*
 * EchOS — user-space system call wrappers.
 *
 * One trap per call and one consistent translation: a negative raw result is
 * -errno, so the wrapper stores `-result` in errno, returns -1 and lets the
 * program use the usual C error convention. getpid()/getticks() cannot fail
 * and return their value directly.
 */

#include <echos/unistd.h>
#include <echos/types.h>

int errno;

/* Turn the kernel's raw result into the C convention. */
static long check(long result) {
    if (result < 0 && result >= -4095) {
        errno = (int)(-result);
        return -1;
    }
    return result;
}

void exit(int status) {
    echos_syscall3(SYS_EXIT, status, 0, 0);
    /* SYS_EXIT never returns; a kernel that let it would run into this. */
    for (;;) {
        __asm__ volatile("hlt");
    }
}

ssize_t write(int fd, const void *buffer, size_t length) {
    return (ssize_t)check(
        echos_syscall3(SYS_WRITE, fd, (long)(uintptr_t)buffer, (long)length));
}

ssize_t read(int fd, void *buffer, size_t length) {
    return (ssize_t)check(
        echos_syscall3(SYS_READ, fd, (long)(uintptr_t)buffer, (long)length));
}

int open(const char *path, int flags) {
    return (int)check(
        echos_syscall3(SYS_OPEN, (long)(uintptr_t)path, flags, 0));
}

int close(int fd) {
    return (int)check(echos_syscall3(SYS_CLOSE, fd, 0, 0));
}

int getpid(void) {
    return (int)echos_syscall3(SYS_GETPID, 0, 0, 0);
}

uint64_t getticks(void) {
    return (uint64_t)echos_syscall3(SYS_GETTICKS, 0, 0, 0);
}

uint64_t uptime_ms(void) {
    /*
     * The PIT is programmed at 100 Hz by the kernel; deriving milliseconds
     * here keeps the ABI to one call instead of adding a second time source.
     * The frequency is part of the boot log, and the kernel asserts it.
     */
    return getticks() * ECHOS_TICK_MS;
}

int getppid(void) {
    return (int)echos_syscall3(SYS_GETPPID, 0, 0, 0);
}

int fork(void) {
    return (int)check(echos_syscall3(SYS_FORK, 0, 0, 0));
}

int execv(const char *path, char *const argv[]) {
    return (int)check(echos_syscall3(SYS_EXEC, (long)(uintptr_t)path,
                                     (long)(uintptr_t)argv, 0));
}

int waitpid(int pid, uint64_t *status) {
    return (int)check(echos_syscall3(SYS_WAIT, (long)pid,
                                     (long)(uintptr_t)status, 0));
}

int wait(uint64_t *status) {
    return waitpid(-1, status);
}

int sleep_ticks(uint64_t ticks) {
    return (int)check(echos_syscall3(SYS_SLEEP, (long)ticks, 0, 0));
}

int sleep_ms(uint64_t milliseconds) {
    if (milliseconds == 0) {
        return sleep_ticks(0);
    }
    /*
     * Round up: a millisecond count is a lower bound on the sleep, and the
     * kernel's resolution is one tick. Saturating the multiplication keeps a
     * huge request from wrapping into a short sleep; the kernel refuses
     * anything above SYS_SLEEP_MAX ticks with EINVAL.
     */
    if (milliseconds > UINT64_MAX / ECHOS_TICK_MS) {
        return -1; /* errno stays as it was: the request cannot be honoured */
    }
    uint64_t ticks = (milliseconds + ECHOS_TICK_MS - 1) / ECHOS_TICK_MS;
    return sleep_ticks(ticks);
}

int yield(void) {
    return (int)check(echos_syscall3(SYS_YIELD, 0, 0, 0));
}

int pipe(int fds[2]) {
    return (int)check(echos_syscall3(SYS_PIPE, (long)(uintptr_t)fds, 0, 0));
}

int dup2(int oldfd, int newfd) {
    return (int)check(echos_syscall3(SYS_DUP2, oldfd, newfd, 0));
}

int getinfo(unsigned index, struct echos_procinfo *out) {
    return (int)check(
        echos_syscall3(SYS_GETINFO, (long)index, (long)(uintptr_t)out, 0));
}

int opendir(const char *path) {
    return (int)check(echos_syscall3(SYS_OPENDIR, (long)(uintptr_t)path, 0, 0));
}

int readdir(int fd, struct echos_dirent *entry) {
    return (int)check(
        echos_syscall3(SYS_READDIR, (long)fd, (long)(uintptr_t)entry, 0));
}

int meminfo(struct echos_meminfo *out) {
    return (int)check(echos_syscall3(SYS_MEMINFO, (long)(uintptr_t)out, 0, 0));
}

int console_clear(void) {
    return (int)check(echos_syscall3(SYS_CLEAR, 0, 0, 0));
}

/* ---- Milestone 11 ------------------------------------------------------- */

void *mmap(void *addr, size_t length, int prot, int flags) {
    long result = echos_syscall4(SYS_MMAP, (long)(uintptr_t)addr, (long)length,
                                 prot, flags);
    if (result < 0 && result >= -4095) {
        errno = (int)(-result);
        return MAP_FAILED;
    }
    return (void *)(uintptr_t)result;
}

int munmap(void *addr, size_t length) {
    return (int)check(echos_syscall3(SYS_MUNMAP, (long)(uintptr_t)addr,
                                     (long)length, 0));
}

int mprotect(void *addr, size_t length, int prot) {
    return (int)check(echos_syscall3(SYS_MPROTECT, (long)(uintptr_t)addr,
                                     (long)length, prot));
}

int memstats(struct echos_memstats *out) {
    return (int)check(
        echos_syscall3(SYS_MEMSTATS, (long)(uintptr_t)out, 0, 0));
}

int uname(struct echos_utsname *out) {
    return (int)check(echos_syscall3(SYS_UNAME, (long)(uintptr_t)out, 0, 0));
}

int clock_gettime(int clock_id, struct echos_timespec *out) {
    return (int)check(echos_syscall3(SYS_CLOCKGETTIME, clock_id,
                                     (long)(uintptr_t)out, 0));
}

int nanosleep(const struct echos_timespec *request) {
    return (int)check(
        echos_syscall3(SYS_NANOSLEEP, (long)(uintptr_t)request, 0, 0));
}

int getpgrp(void) {
    return (int)echos_syscall3(SYS_GETPGRP, 0, 0, 0);
}

int setpgid(int pid, int pgid) {
    return (int)check(echos_syscall3(SYS_SETPGID, pid, pgid, 0));
}

int getprio(void) {
    return (int)echos_syscall3(SYS_GETPRIO, 0, 0, 0);
}

int setprio(int priority) {
    return (int)check(echos_syscall3(SYS_SETPRIO, priority, 0, 0));
}

int schedstat(struct echos_schedstat *out) {
    return (int)check(
        echos_syscall3(SYS_SCHEDSTAT, (long)(uintptr_t)out, 0, 0));
}

int fstat(int fd, struct echos_stat *out) {
    return (int)check(
        echos_syscall3(SYS_FSTAT, fd, (long)(uintptr_t)out, 0));
}

int stat(const char *path, struct echos_stat *out) {
    return (int)check(echos_syscall3(SYS_STAT, (long)(uintptr_t)path,
                                     (long)(uintptr_t)out, 0));
}

/* ---- Milestone 15 ------------------------------------------------------- */

int mkdir(const char *path) {
    return (int)check(echos_syscall3(SYS_MKDIR, (long)(uintptr_t)path, 0, 0));
}

int unlink(const char *path) {
    return (int)check(echos_syscall3(SYS_UNLINK, (long)(uintptr_t)path, 0, 0));
}

int rmdir(const char *path) {
    return (int)check(echos_syscall3(SYS_RMDIR, (long)(uintptr_t)path, 0, 0));
}

int rename(const char *from, const char *to) {
    return (int)check(echos_syscall3(SYS_RENAME, (long)(uintptr_t)from,
                                     (long)(uintptr_t)to, 0));
}

int sync(void) {
    return (int)check(echos_syscall3(SYS_SYNC, 0, 0, 0));
}

const char *process_state_name(uint32_t state) {
    switch (state) {
        case ECHOS_PROC_CREATED: return "created";
        case ECHOS_PROC_READY: return "ready";
        case ECHOS_PROC_RUNNING: return "running";
        case ECHOS_PROC_BLOCKED: return "blocked";
        case ECHOS_PROC_ZOMBIE: return "zombie";
        case ECHOS_PROC_REAPED: return "reaped";
    }
    return "unknown";
}
