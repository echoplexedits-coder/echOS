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

/* ---- Milestone 20: the user-space graphics architecture ------------------- */

int netinfo(struct echos_netinfo *info) {
    return (int)check(echos_syscall3(SYS_NETINFO, (long)(uintptr_t)info, 0, 0));
}

int shm_create(const char *name, size_t size) {
    return (int)check(echos_syscall3(SYS_SHMCREATE, (long)(uintptr_t)name,
                                      (long)size, 0));
}

int shm_attach(int id, void **address) {
    if (address == NULL) {
        errno = EINVAL;
        return -1;
    }
    return (int)check(echos_syscall3(SYS_SHM_ATTACH, id,
                                     (long)(uintptr_t)address, 0));
}

int msg_send(int pid, const void *data, size_t length) {
    return (int)check(echos_syscall3(SYS_MSGSEND, pid,
                                     (long)(uintptr_t)data,
                                     (long)length));
}

int msg_recv(struct echos_msg *message) {
    return (int)check(echos_syscall3(SYS_MSGRECV, (long)(uintptr_t)message,
                                     0, 0));
}

int gfx_server(void) {
    return (int)echos_syscall3(SYS_GFXSERVER, 0, 0, 0);
}

int screen_info(struct echos_screeninfo *info) {
    return (int)check(echos_syscall3(SYS_SCREENINFO, (long)(uintptr_t)info, 0,
                                     0));
}

int gpu_available(void) {
    long r = echos_syscall3(SYS_GPUAVAILABLE, 0, 0, 0);
    return r > 0 ? 1 : 0;
}

int gpu_present(void) {
    return (int)check(echos_syscall3(SYS_GPUPRESENT, 0, 0, 0));
}

int gpu_present_region(int x, int y, int w, int h) {
    return (int)check(echos_syscall4(SYS_GPUPRESENT, (long)x, (long)y, (long)w,
                                     (long)h));
}

int screen_map(void) {
    return (int)check(echos_syscall3(SYS_SCREENMAP, 0, 0, 0));
}

int poll(unsigned events, int pipe_fd, uint64_t timeout_ticks) {
    return (int)check(echos_syscall3(SYS_POLL, events, pipe_fd, timeout_ticks));
}

int input_poll(struct echos_input_event *event) {
    return (int)echos_syscall3(SYS_INPUTPOLL, (long)(uintptr_t)event, 0, 0);
}

int input_wait(struct echos_input_event *event, uint64_t ticks) {
    return (int)check(echos_syscall3(SYS_INPUTWAIT, (long)(uintptr_t)event,
                                     (long)ticks, 0));
}

int waitpid_flags(int pid, uint64_t *status, int options) {
    return (int)check(echos_syscall3(SYS_WAIT, (long)pid,
                                     (long)(uintptr_t)status,
                                     (long)options));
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

/* ---- Milestone 18: signals, sessions, terminal -------------------------- */

void (*signal(int signum, void (*handler)(int)))(int) {
    struct echos_sigaction act;
    struct echos_sigaction old;
    act.handler = (uint64_t)(uintptr_t)handler;
    act.restorer = (uint64_t)(uintptr_t)__echos_signal_restorer;
    act.mask = 0;
    act.flags = 0;
    if (sigaction(signum, &act, &old) < 0) {
        return SIG_ERR;
    }
    return (void (*)(int))(uintptr_t)old.handler;
}

int sigaction_simple(int signum, void (*handler)(int), echos_sigset_t mask) {
    struct echos_sigaction act;
    act.handler = (uint64_t)(uintptr_t)handler;
    act.restorer = (uint64_t)(uintptr_t)__echos_signal_restorer;
    act.mask = (uint64_t)mask;
    act.flags = 0;
    return (int)check(echos_syscall3(SYS_SIGACTION, signum,
                                     (long)(uintptr_t)&act, 0));
}

int sigaction(int signum, const struct echos_sigaction *act,
              struct echos_sigaction *oldact) {
    return (int)check(echos_syscall3(SYS_SIGACTION, signum,
                                     (long)(uintptr_t)act,
                                     (long)(uintptr_t)oldact));
}

int sigprocmask(int how, const echos_sigset_t *set, echos_sigset_t *oldset) {
    return (int)check(echos_syscall3(SYS_SIGPROCMASK, how,
                                     (long)(uintptr_t)set,
                                     (long)(uintptr_t)oldset));
}

int sigpending(echos_sigset_t *set) {
    return (int)check(
        echos_syscall3(SYS_SIGPENDING, (long)(uintptr_t)set, 0, 0));
}

int sigsuspend(const echos_sigset_t *mask) {
    return (int)check(
        echos_syscall3(SYS_SIGSUSPEND, (long)(uintptr_t)mask, 0, 0));
}

int raise(int signum) {
    return (int)check(echos_syscall3(SYS_KILL, (long)getpid(), signum, 0));
}

int kill(int pid, int signum) {
    return (int)check(echos_syscall3(SYS_KILL, pid, signum, 0));
}

int setsid(void) {
    return (int)check(echos_syscall3(SYS_SETSID, 0, 0, 0));
}

int getsid(int pid) {
    return (int)check(echos_syscall3(SYS_GETSID, pid, 0, 0));
}

int waitpgid(int pgid, uint64_t *status, int options) {
    if (pgid <= 0) {
        return (int)check(echos_syscall3(SYS_WAIT, -1,
                                         (long)(uintptr_t)status, options));
    }
    return (int)check(echos_syscall3(SYS_WAIT, -(long)pgid,
                                     (long)(uintptr_t)status, options));
}

int tcgetattr(int fd, struct echos_termios *settings) {
    return (int)check(echos_syscall3(SYS_TCGETATTR, fd,
                                     (long)(uintptr_t)settings, 0));
}

int tcsetattr(int fd, int action, const struct echos_termios *settings) {
    return (int)check(echos_syscall3(SYS_TCSETATTR, fd, action,
                                     (long)(uintptr_t)settings));
}

int tcgetpgrp(int fd) {
    return (int)check(echos_syscall3(SYS_TCGETPGRP, fd, 0, 0));
}

int tcsetpgrp(int fd, int pgrp) {
    return (int)check(echos_syscall3(SYS_TCSETPGRP, fd, pgrp, 0));
}

const char *process_state_name(uint32_t state) {
    switch (state) {
        case ECHOS_PROC_CREATED: return "created";
        case ECHOS_PROC_READY: return "ready";
        case ECHOS_PROC_RUNNING: return "running";
        case ECHOS_PROC_BLOCKED: return "blocked";
        case ECHOS_PROC_ZOMBIE: return "zombie";
        case ECHOS_PROC_REAPED: return "reaped";
        case ECHOS_PROC_STOPPED: return "stopped";
    }
    return "unknown";
}
