/*
 * BADCALL.ELF — the malformed-argument contract of the system call interface.
 *
 * Every check here is something a broken or hostile program can do: null and
 * wild pointers, sizes that overflow, descriptors that are not open, negative
 * or oversized lengths, misaligned addresses and impossible mmap flags. The
 * kernel must answer each one with the documented -errno and keep running; a
 * panic, a silent success or a wrong error fails the program (and therefore the
 * boot test, which treats a non-zero exit as a failure).
 *
 * The last checks prove the process is still healthy after all of it: it can
 * map and unmap a page, read its own pid and exit cleanly.
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define PAGE 4096ULL

static int failures;
static int refused;

static void expect(int result, int wanted, const char *what) {
    if (result != -1) {
        printf("BADCALL: FAILED - %s was accepted (%d)\n", what, result);
        failures++;
        return;
    }
    if (errno != wanted) {
        printf("BADCALL: FAILED - %s gave errno %d, wanted %d\n", what, errno,
               wanted);
        failures++;
        return;
    }
    refused++;
}

static void expect_mmap(void *result, int wanted, const char *what) {
    if (result != MAP_FAILED) {
        printf("BADCALL: FAILED - %s was accepted\n", what);
        failures++;
        return;
    }
    if (errno != wanted) {
        printf("BADCALL: FAILED - %s gave errno %d, wanted %d\n", what, errno,
               wanted);
        failures++;
        return;
    }
    refused++;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    static char buffer[8] = "probe";
    struct echos_stat info;
    struct echos_timespec sleep_time;
    struct echos_utsname name;
    int pid = getpid();

    printf("BADCALL: start pid %u\n", (unsigned)pid);

    /* ---- buffers the kernel must not touch ------------------------------ */

    expect((int)write(1, NULL, 1), EFAULT, "write with a null buffer");
    expect((int)write(1, (const void *)0xdead0000ULL, 16), EFAULT,
           "write from an unmapped address");
    expect((int)read(0, NULL, 1), EFAULT, "read into a null buffer");
    expect((int)write(1, buffer, (size_t)-1), EINVAL,
           "write with a wrapped length");
    expect((int)read(0, buffer, (size_t)-1), EINVAL,
           "read with a wrapped length");

    /* ---- descriptors ---------------------------------------------------- */

    expect(close(999), EBADF, "close of a descriptor that is not open");
    expect((int)write(999, buffer, 1), EBADF, "write to a closed descriptor");
    expect(fstat(999, &info), EBADF, "fstat of a closed descriptor");

    /* ---- paths and metadata --------------------------------------------- */

    expect(open(NULL, 0), EFAULT, "open with a null path");
    expect(open("relative", 0), EINVAL, "open of a relative path");
    expect(open("/MISSING.TXT", 0), ENOENT, "open of a missing file");
    expect(stat(NULL, &info), EFAULT, "stat with a null path");
    expect(stat("/HELLO.TXT", NULL), EFAULT, "stat into a null buffer");
    expect(uname(NULL), EFAULT, "uname into a null buffer");

    /* ---- time ----------------------------------------------------------- */

    expect(nanosleep(NULL), EFAULT, "nanosleep with a null request");
    sleep_time.seconds = 0;
    sleep_time.nanoseconds = 1000000000LL;
    expect(nanosleep(&sleep_time), EINVAL,
           "nanosleep with a nanosecond field out of range");

    /* ---- mapping arguments ---------------------------------------------- */

    expect_mmap(mmap(NULL, 0, ECHOS_PROT_READ,
                     ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS),
                EINVAL, "mmap of zero bytes");
    expect_mmap(mmap((void *)0x1234ULL, PAGE, ECHOS_PROT_READ,
                     ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS),
                EINVAL, "mmap at a misaligned address");
    expect_mmap(mmap(NULL, (size_t)-PAGE, ECHOS_PROT_READ,
                     ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS),
                EINVAL, "mmap of a length that wraps");
    expect_mmap(mmap(NULL, PAGE, 0, ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS),
                ENOTSUP, "mmap with no read permission");
    expect(munmap((void *)0x1234ULL, PAGE), EINVAL, "munmap of a misaligned address");
    expect(mprotect((void *)0x1234ULL, PAGE, ECHOS_PROT_READ), EINVAL,
           "mprotect of a misaligned address");
    expect(mprotect(NULL, 0, ECHOS_PROT_READ), EINVAL,
           "mprotect of zero bytes");

    /* ---- process arguments ---------------------------------------------- */

    expect(setprio(99), EINVAL, "setprio above the priority range");
    expect(setpgid(999999, 0), ESRCH, "setpgid for a pid that does not exist");

    if (failures != 0) {
        printf("BADCALL: FAILED - %d malformed calls were mishandled\n",
               failures);
        return 1;
    }

    /* ---- the process survived all of it --------------------------------- */

    void *page = mmap(NULL, PAGE, ECHOS_PROT_READ | ECHOS_PROT_WRITE,
                      ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS);
    if (page == MAP_FAILED) {
        printf("BADCALL: FAILED - a valid mmap no longer works\n");
        return 1;
    }
    ((volatile char *)page)[PAGE - 1] = 0x5A;
    if (((volatile char *)page)[PAGE - 1] != 0x5A) {
        printf("BADCALL: FAILED - the mapping does not hold data\n");
        return 1;
    }
    if (munmap(page, PAGE) != 0) {
        printf("BADCALL: FAILED - the mapping could not be released\n");
        return 1;
    }
    if (getpid() != pid) {
        printf("BADCALL: FAILED - the process identity changed\n");
        return 1;
    }
    if (uname(&name) != 0) {
        printf("BADCALL: FAILED - a valid uname no longer works\n");
        return 1;
    }

    printf("BADCALL: %d malformed calls refused, kernel intact, pid %u\n",
           refused, (unsigned)getpid());
    return 0;
}
