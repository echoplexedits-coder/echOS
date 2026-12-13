/*
 * EchOS — system call numbers, in a form an assembly file can include.
 *
 * <echos/abi.h> includes this header, so C code keeps seeing every number where
 * it always did. It exists separately because a .S file cannot include abi.h
 * itself: the C structs and typedefs in there are not assembler syntax. Splitting
 * the numbers out means the user runtime's signal restorer names SYS_SIGRETURN
 * symbolically instead of hard-coding 44, with no chance of the two drifting.
 */
#ifndef ECHOS_SYSCALL_NUMBERS_H
#define ECHOS_SYSCALL_NUMBERS_H

#define SYS_EXIT     0 /* exit(code)              - never returns            */
#define SYS_WRITE    1 /* write(fd, buffer, len)  - bytes written or -errno */
#define SYS_GETTICKS 2 /* getticks()              - timer ticks since boot  */
#define SYS_GETPID   3 /* getpid()                - the calling process's id*/
#define SYS_OPEN     4 /* open(path, flags)       - fd or -errno            */
#define SYS_READ     5 /* read(fd, buffer, len)   - bytes read or -errno    */
#define SYS_CLOSE    6 /* close(fd)               - 0 or -errno             */
#define SYS_FORK     7 /* fork()                  - child pid in parent, 0 in child */
#define SYS_EXEC     8 /* exec(path, argv)        - never returns on success */
#define SYS_WAIT     9 /* wait(pid, &status)      - child pid or -errno     */
#define SYS_SLEEP   10 /* sleep(ticks)            - 0 after at least ticks  */
#define SYS_YIELD   11 /* yield()                 - 0                      */
#define SYS_PIPE    12 /* pipe(int fds[2])        - 0 or -errno             */
#define SYS_GETINFO 13 /* getinfo(index, &info)   - 1, 0 at end, or -errno   */
#define SYS_GETPPID 14 /* getppid()               - parent pid, 0 for none   */
#define SYS_OPENDIR 15 /* opendir(path)           - directory fd or -errno   */
#define SYS_READDIR 16 /* readdir(fd, &entry)     - 1, 0 at end, or -errno   */
#define SYS_MEMINFO 17 /* meminfo(&meminfo)       - 0 or -errno             */
#define SYS_CLEAR   18 /* clear()                 - 0 (clears the console)  */

/*
 * Milestone 11. Same convention, with the fourth argument in r10 (the x86_64
 * syscall register, kept even though this kernel enters through int 0x80 so
 * the ABI stays portable to a SYSCALL gate later).
 */
#define SYS_MMAP       19 /* mmap(addr, len, prot, flags) - base or -errno  */
#define SYS_MUNMAP     20 /* munmap(addr, len)       - 0 or -errno            */
#define SYS_MPROTECT   21 /* mprotect(addr, len, prot) - 0 or -errno         */
#define SYS_MEMSTATS   22 /* memstats(&stats)        - 0 or -errno            */
#define SYS_UNAME      23 /* uname(&uts)             - 0 or -errno            */
#define SYS_CLOCKGETTIME 24 /* clock_gettime(id, &ts) - 0 or -errno          */
#define SYS_NANOSLEEP  25 /* nanosleep(&ts)          - 0 or -errno            */
#define SYS_GETPGRP    26 /* getpgrp()               - process group id       */
#define SYS_SETPGID    27 /* setpgid(pid, pgid)      - 0 or -errno            */
#define SYS_GETPRIO    28 /* getprio()               - scheduling priority    */
#define SYS_SETPRIO    29 /* setprio(prio)           - 0 or -errno            */
#define SYS_SCHEDSTAT  30 /* schedstat(&stats)       - 0 or -errno            */
#define SYS_FSTAT      31 /* fstat(fd, &stat)        - 0 or -errno            */
#define SYS_STAT       32 /* stat(path, &stat)       - 0 or -errno            */
#define SYS_DUP2       33 /* dup2(oldfd, newfd)      - newfd or -errno         */

/*
 * Milestone 15: filesystem mutation. The existing calls gained flags (open)
 * and file support (write, read, fstat); these four are genuinely new
 * operations. Same convention as everything else.
 */
#define SYS_MKDIR      34 /* mkdir(path)             - 0 or -errno            */
#define SYS_UNLINK     35 /* unlink(path)            - 0 or -errno            */
#define SYS_RMDIR      36 /* rmdir(path)             - 0 or -errno            */
#define SYS_RENAME     37 /* rename(from, to)        - 0 or -errno            */
#define SYS_SYNC       38 /* sync()                  - 0 or -errno            */

/*
 * Milestone 18: signals, process groups, sessions and the terminal. The
 * existing numbers are untouched; these are appended so every kernel and
 * userland declaration keeps the same meaning.
 *
 * SYS_WAIT gained a third argument (options) rather than a new call: every
 * existing caller passes 0 there, so old binaries keep the old behaviour.
 */
#define SYS_KILL        39 /* kill(pid, sig)          - 0 or -errno            */
#define SYS_SIGACTION   40 /* sigaction(sig, &act, &old) - 0 or -errno         */
#define SYS_SIGPROCMASK 41 /* sigprocmask(how, &set, &old) - 0 or -errno       */
#define SYS_SIGPENDING  42 /* sigpending(&set)        - 0 or -errno            */
#define SYS_SIGSUSPEND  43 /* sigsuspend(&mask)       - -EINTR when a signal ran */
#define SYS_SIGRETURN   44 /* sigreturn(&context)     - never returns normally   */
#define SYS_SETSID      45 /* setsid()                - new session id or -errno */
#define SYS_GETSID      46 /* getsid(pid)             - session id or -errno   */
#define SYS_TCGETATTR   47 /* tcgetattr(fd, &termios) - 0 or -errno            */
#define SYS_TCSETATTR   48 /* tcsetattr(fd, action, &termios) - 0 or -errno    */
#define SYS_TCGETPGRP   49 /* tcgetpgrp(fd)           - foreground pgrp or -errno */
#define SYS_TCSETPGRP   50 /* tcsetpgrp(fd, pgrp)     - 0 or -errno            */
#define SYS_PCILIST     51 /* pcilist()              - print PCI devices  */
#define SYS_NETINFO     52 /* netinfo(&info, len)    - 0 or -errno        */
#define SYS_NETPING     53 /* netping(ip, count, &r) - replies or -errno  */
#define SYS_NETDNS      54 /* netdns(name, &ip)      - 0 or -errno        */
#define SYS_NETUDP      55 /* netudp(port, buf, len) - reply length or -errno */
/*
 * Milestone 20: the user-space graphics architecture. The kernel takes no
 * part in drawing a window; these calls only move memory, messages, the one
 * screen mapping and input events between processes.
 */
#define SYS_SHMCREATE   56 /* shmcreate(name, size)     - id or -errno       */
#define SYS_SHM_ATTACH  57 /* shm_attach(id, &address)  - 0 or -errno         */
#define SYS_MSGSEND     58 /* msgsend(pid, buf, len)   - bytes or -errno      */
#define SYS_MSGRECV     59 /* msgrecv(&message)        - 1, 0 or -errno        */
#define SYS_GFXSERVER   60 /* gfxserver()              - server pid, 0 for none*/
#define SYS_SCREENINFO  61 /* screeninfo(&info)        - 0 or -errno          */
#define SYS_SCREENMAP   62 /* screenmap()              - 0 or -errno          */
#define SYS_INPUTPOLL   63 /* inputpoll(&event)        - 1, 0 or -errno        */
#define SYS_INPUTWAIT   64 /* inputwait(&event, ticks)- 1, 0 or -errno        */
#define SYS_GPUAVAILABLE 65 /* gpuavailable()           - 1 or 0                */
#define SYS_GPUPRESENT  66 /* gpupresent()             - 0 or -errno           */
#define SYS_HTTPGET 67
#define SYS_RANDOM 68
#define SYS_RTC 69
#define SYS_TCP 70
#define SYS_POLL 71
#define SYS_SYSCALL_COUNT 72

#endif /* ECHOS_SYSCALL_NUMBERS_H */
