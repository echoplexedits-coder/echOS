/* A normal glibc PIE, executed inside echOS before running Firefox. */
#define _GNU_SOURCE
#include <asm/prctl.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <poll.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Probe failed at %d\n", __LINE__); return 1; } } while (0)

static _Thread_local volatile long local = 123;
static atomic_int ready, go;
static long identifiers[2];

static void *worker(void *arg) {
    long slot = (long)arg;
    long tid = syscall(SYS_gettid);
    identifiers[slot] = tid;
    int ok = local == 123 && tid > 0 && tid != getpid();
    local = tid;
    atomic_fetch_add(&ready, 1);
    while (!atomic_load(&go)) sched_yield();
    return (void *)(intptr_t)(ok && local == tid);
}

static void *pipe_worker(void *arg) {
    int fd = *(int *)arg;
    char ch = 0;
    atomic_store(&ready, 1);
    return (void *)(intptr_t)(read(fd, &ch, 1) == 1 && ch == 'X');
}

static int check_packets(void) {
    int pair[2], enabled = 1;
    CHECK(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair));
    CHECK(!setsockopt(pair[1], SOL_SOCKET, SO_PASSCRED, &enabled, sizeof(enabled)));
    CHECK(!fcntl(pair[1], F_SETFL, O_NONBLOCK));
    char bytes[16];
    CHECK(read(pair[1], bytes, sizeof(bytes)) < 0 && errno == EAGAIN);
    CHECK(write(pair[0], "first", 5) == 5);
    CHECK(write(pair[0], "second", 6) == 6);
    struct iovec vec = {bytes, sizeof(bytes)};
    union { struct cmsghdr align; char data[CMSG_SPACE(sizeof(struct ucred))]; } control;
    struct msghdr msg = {.msg_iov = &vec, .msg_iovlen = 1,
        .msg_control = control.data, .msg_controllen = sizeof(control.data)};
    CHECK(recvmsg(pair[1], &msg, 0) == 5 && !memcmp(bytes, "first", 5));
    struct cmsghdr *hdr = CMSG_FIRSTHDR(&msg);
    CHECK(hdr && hdr->cmsg_level == SOL_SOCKET && hdr->cmsg_type == SCM_CREDENTIALS);
    struct ucred cred;
    memcpy(&cred, CMSG_DATA(hdr), sizeof(cred));
    CHECK(cred.pid == getpid() && cred.uid == getuid() && cred.gid == getgid());
    CHECK(read(pair[1], bytes, 3) == 3 && !memcmp(bytes, "sec", 3));
    CHECK(write(pair[1], "ok", 2) == 2 && read(pair[0], bytes, sizeof(bytes)) == 2);
    CHECK(!close(pair[0]) && !read(pair[1], bytes, sizeof(bytes)));
    CHECK(!close(pair[1]));
    puts("packet boundaries and sender credentials passed");
    return 0;
}

static int check_streams(void) {
    int pair[2];
    char bytes[8];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    CHECK(write(pair[0], "hello", 5) == 5);
    CHECK(read(pair[1], bytes, 2) == 2 && !memcmp(bytes, "he", 2));
    CHECK(read(pair[1], bytes, sizeof(bytes)) == 3 && !memcmp(bytes, "llo", 3));
    CHECK(write(pair[0], "world", 5) == 5);
    struct iovec vec = {bytes, 2};
    struct msghdr msg = {.msg_iov = &vec, .msg_iovlen = 1};
    CHECK(recvmsg(pair[1], &msg, 0) == 2 && !memcmp(bytes, "wo", 2));
    CHECK(!(msg.msg_flags & MSG_TRUNC));
    CHECK(read(pair[1], bytes, sizeof(bytes)) == 3 && !memcmp(bytes, "rld", 3));
    vec.iov_base = "send";
    vec.iov_len = 4;
    CHECK(sendmsg(pair[0], &msg, MSG_NOSIGNAL) == 4);
    CHECK(read(pair[1], bytes, sizeof(bytes)) == 4 && !memcmp(bytes, "send", 4));
    CHECK(read(pair[1], bytes, sizeof(bytes)) == -1 && errno == EAGAIN);
    CHECK(write(pair[0], "xy", 2) == 2);
    CHECK(!close(pair[0]));
    CHECK(read(pair[1], bytes, sizeof(bytes)) == 2 && !memcmp(bytes, "xy", 2));
    CHECK(read(pair[1], bytes, sizeof(bytes)) == 0);
    CHECK(!close(pair[1]));
    puts("Unix stream socket pairs passed");
    return 0;
}

int main(void) {
    CHECK(!check_packets());
    CHECK(!check_streams());
    errno = 0;
    CHECK(getauxval(AT_SECURE) == 0 && !errno);
    CHECK(getauxval(AT_EUID) == geteuid());
    int wake[2];
    CHECK(!pipe2(wake, O_CLOEXEC | O_NONBLOCK));
    char byte;
    CHECK(read(wake[0], &byte, 1) < 0 && errno == EAGAIN);
    struct pollfd item = {wake[0], POLLIN, 0};
    CHECK(poll(&item, 1, 0) == 0);
    CHECK(write(wake[1], "W", 1) == 1);
    CHECK(ppoll(&item, 1, NULL, NULL) == 1 && item.revents == POLLIN);
    CHECK(read(wake[0], &byte, 1) == 1 && byte == 'W');
    CHECK(!close(wake[0]) && !close(wake[1]));
    unsigned char seed[16];
    CHECK(getauxval(AT_RANDOM) && getauxval(AT_BASE) && getauxval(AT_ENTRY));
    CHECK(getrandom(seed, sizeof(seed), 0) == sizeof(seed));
    unsigned long fs;
    CHECK(!syscall(SYS_arch_prctl, ARCH_GET_FS, &fs) && fs);
    CHECK(syscall(SYS_arch_prctl, ARCH_SET_FS, ~0UL) == -1 && errno == EPERM);
    char path[128] = {0};
    CHECK(readlink("/proc/self/exe", path, sizeof(path)) > 0);
    CHECK(!strcmp(path, "/BIN/PROBE.GNU"));
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0);
    int priv = MAP_PRIVATE | MAP_ANONYMOUS;
    int rw = PROT_READ | PROT_WRITE;
    char *region = mmap(NULL, 12288, PROT_NONE, priv, -1, 0);
    CHECK(region != MAP_FAILED && !mprotect(region + 4096, 4096, rw));
    CHECK(pread(fd, region, 4, 0) == -1 && errno == EFAULT);
    CHECK(pread(fd, region + 8192, 4, 0) == -1 && errno == EFAULT);
    CHECK(pread(fd, region + 4096, 4, 0) == 4);
    CHECK(!memcmp(region + 4096, "\177ELF", 4));
    CHECK(mmap(region + 4096, 4096, rw, priv | MAP_FIXED, -1, 0) == region + 4096);
    CHECK(!region[4096]);
    CHECK(mmap(region + 4096, 4096, rw | PROT_EXEC, priv | MAP_FIXED, -1, 0) == MAP_FAILED);
    CHECK(!munmap(region, 12288) && !close(fd));

    void *lib = dlopen("/BIN/libmozsqlite3.so", RTLD_NOW);
    CHECK(lib);
    const char *(*version)(void) = dlsym(lib, "sqlite3_libversion");
    CHECK(version && version()[0] == '3');
    printf("Mozilla SQLite %s loaded\n", version());
    CHECK(!dlclose(lib));

    local = 456;
    pthread_t threads[2];
    for (long i = 0; i < 2; i++)
        CHECK(!pthread_create(&threads[i], NULL, worker, (void *)i));
    while (atomic_load(&ready) != 2) sched_yield();
    atomic_store(&go, 1);
    for (int i = 0; i < 2; i++) {
        void *result = NULL;
        CHECK(!pthread_join(threads[i], &result) && result == (void *)1);
    }
    CHECK(identifiers[0] != identifiers[1] && local == 456);
    int fds[2];
    CHECK(!pipe2(fds, O_CLOEXEC));
    CHECK(fcntl(fds[0], F_GETFD) == FD_CLOEXEC);
    atomic_store(&ready, 0);
    CHECK(!pthread_create(&threads[0], NULL, pipe_worker, fds));
    while (!atomic_load(&ready)) sched_yield();
    CHECK(write(fds[1], "X", 1) == 1);
    void *result = NULL;
    CHECK(!pthread_join(threads[0], &result) && result == (void *)1);
    puts("glibc mapping, TLS and pthread join passed");

    /* exit_group must interrupt the reader and release both endpoints. */
    atomic_store(&ready, 0);
    CHECK(!pthread_create(&threads[1], NULL, pipe_worker, fds));
    while (!atomic_load(&ready)) sched_yield();
    puts("pipe round trip passed, exiting with a live worker");
    return 0;
}
