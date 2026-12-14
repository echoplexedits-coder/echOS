/* A normal glibc PIE, executed inside echOS before running Firefox. */
#define _GNU_SOURCE
#include <asm/prctl.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/random.h>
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

int main(void) {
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
