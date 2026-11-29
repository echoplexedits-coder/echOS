/*
 * PROCESSTEST.ELF — the process information and memory syscalls.
 *
 * Enumerates the process table through getinfo(), requiring that this process
 * appears in it with a sane state and parent, that names are terminated, and
 * that enumeration stops with 0. Then it checks getppid() against what getinfo
 * reported, and the memory counters against reality (frames, ticks, heap).
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

static int fail(const char *message) {
    printf("PROCESSTEST: FAILED - %s\n", message);
    return 1;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    int self = getpid();
    int parent = getppid();
    printf("PROCESSTEST: pid %u, ppid %u\n", (unsigned)self,
           (unsigned)parent);

    struct echos_procinfo info;
    int found = 0;
    int entries = 0;
    for (unsigned index = 0; index < 64; index++) {
        int result = getinfo(index, &info);
        if (result < 0) {
            return fail("getinfo failed inside the table");
        }
        if (result == 0) {
            break;
        }
        entries++;

        if (info.name[31] != '\0') {
            return fail("a process name was not terminated");
        }
        if (info.state > ECHOS_PROC_ZOMBIE) {
            printf("PROCESSTEST: state %u out of range\n", (unsigned)info.state);
            return fail("getinfo returned an unknown state");
        }

        if (info.pid == (uint32_t)self) {
            found++;
            if (info.ppid != (uint32_t)parent) {
                printf("PROCESSTEST: getinfo ppid %u, getppid %u\n",
                       (unsigned)info.ppid, (unsigned)parent);
                return fail("getinfo and getppid disagree about the parent");
            }
            if (info.state != ECHOS_PROC_RUNNING) {
                printf("PROCESSTEST: our state is %s\n",
                       process_state_name(info.state));
                return fail("the running process is not reported as running");
            }
        }
    }
    if (entries == 0) {
        return fail("the process table reported no processes at all");
    }
    if (found != 1) {
        printf("PROCESSTEST: found ourselves %d times\n", found);
        return fail("this process does not appear exactly once");
    }
    printf("PROCESSTEST: %d processes enumerated, self present once\n", entries);

    /* A child must see this process as its parent. */
    int child = fork();
    if (child < 0) {
        return fail("fork failed");
    }
    if (child == 0) {
        if (getppid() != self) {
            printf("PROCESSTEST: child ppid %u, expected %u\n",
                   (unsigned)getppid(), (unsigned)self);
            return 1;
        }
        /*
         * The parent is blocked in waitpid while the child runs, so a real
         * table must show at least two live processes here, with the parent
         * in the blocked state and the child running inside its syscall.
         */
        struct echos_procinfo child_info;
        int visible = 0;
        bool saw_parent = false;
        for (unsigned index = 0; index < 64; index++) {
            int result = getinfo(index, &child_info);
            if (result == 0) {
                break;
            }
            if (result < 0) {
                return 1;
            }
            visible++;
            if (child_info.pid == (uint32_t)getpid()) {
                if (child_info.state != ECHOS_PROC_RUNNING &&
                    child_info.state != ECHOS_PROC_READY) {
                    printf("PROCESSTEST: child state %s\n",
                           process_state_name(child_info.state));
                    return 1;
                }
            }
            if (child_info.pid == (uint32_t)getppid()) {
                saw_parent = true;
                if (child_info.state != ECHOS_PROC_BLOCKED) {
                    printf("PROCESSTEST: blocked parent reported as %s\n",
                           process_state_name(child_info.state));
                    return 1;
                }
            }
        }
        printf("PROCESSTEST: child sees %d processes, parent blocked\n",
               visible);
        if (visible < 2 || !saw_parent) {
            return 1;
        }
        return 0;
    }
    uint64_t status = 0;
    if (waitpid(child, &status) != child || status != 0) {
        return fail("the child did not confirm this process as its parent");
    }

    /* Real memory counters, checked against what they claim to describe. */
    struct echos_meminfo mem;
    if (meminfo(&mem) != 0) {
        return fail("meminfo failed");
    }
    if (mem.frames_total == 0 || mem.frames_free > mem.frames_total) {
        return fail("meminfo reported impossible frame counts");
    }
    if (mem.tick_hz != ECHOS_TIMER_HZ) {
        printf("PROCESSTEST: tick_hz %u\n", (unsigned)mem.tick_hz);
        return fail("meminfo reported the wrong timer frequency");
    }
    if (mem.user_spaces == 0 || mem.user_frames == 0) {
        return fail("meminfo says no user address space is mapped");
    }
    if (mem.heap_used == 0) {
        return fail("meminfo says the kernel heap is empty");
    }
    if (mem.processes < 2) {
        return fail("meminfo counted fewer processes than are running");
    }
    printf("PROCESSTEST: %u frames (%u free), %u user frames in %u spaces, "
           "heap %u/%u\n", (unsigned)mem.frames_total, (unsigned)mem.frames_free,
           (unsigned)mem.user_frames, (unsigned)mem.user_spaces,
           (unsigned)mem.heap_used, (unsigned)mem.heap_free);

    /* Enumeration past the end must stay 0, not fail or wrap. */
    for (unsigned index = 64; index < 70; index++) {
        if (getinfo(index, &info) != 0) {
            return fail("getinfo past the end of the table did not return 0");
        }
    }

    print_line("PROCESSTEST: process table and memory counters are consistent");
    return 0;
}
