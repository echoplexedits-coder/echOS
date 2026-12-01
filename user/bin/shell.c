/*
 * EchOS — the native shell.
 *
 * This is an ordinary ring-3 ELF64 program: the kernel loads it like any other
 * application, and everything it does goes through syscalls. There is no
 * command parsing in the kernel.
 *
 * The line grammar is deliberately small but real:
 *
 *   line    := stage ('|' stage)*                  at most 4 stages
 *   stage   := word+ ('<' word)? ('>' word | '>>' word)?
 *   word    := ('\'' literal '\'' | '"' quoted '"' | '\\' char | $NAME | char)+
 *
 * Single quotes are literal, double quotes allow `\$`, `\"`, `\\` and
 * `$NAME`, and `\` outside quotes escapes any one character. A `$NAME` that is
 * unset expands to nothing; a `$` with no name after it stays literal. An
 * empty quoted word is a real, empty argument. Up to 8 words per stage, 192
 * bytes per word or line. Anything the grammar does not accept is refused with
 * a message and status 2 rather than truncated or half-run.
 *
 * `<` reads a stage's input from a file, `>` truncates and writes a stage's
 * output to one, and `>>` appends. The redirect is set up in the child before
 * the command runs, so a file that cannot be created fails that stage without
 * running it, and a stage that also has a pipe sends its output to the file.
 * The shell itself is never redirected.
 *
 * Built-ins are implemented here (cd and pwd need shell state, echo and help
 * are text, clear/ps/mem/uptime and history use shell state or syscalls); any
 * other command is a real executable: the shell forks, the child execs the
 * program and the parent waits for it, printing the exit status. A bare name is
 * looked up in $PATH as NAME.ELF; a name containing '/' is resolved against the
 * working directory, an absolute one is used as given.
 *
 * A pipeline runs every stage in its own child process, connected with real
 * pipes and dup2(), so built-ins and external programs compose the same way.
 * The pipeline's status is the last stage's, and its diagnostics go to fd 2 so
 * a redirection of standard output cannot swallow them.
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>
#include <echos/types.h>
#include <echos/abi.h>

#define SHELL_LINE_MAX 192
#define SHELL_ARGS_MAX 8
#define SHELL_STAGES_MAX 4
#define SHELL_PATH_MAX 128
#define SHELL_HISTORY_MAX 8

static char cwd[SHELL_PATH_MAX];
static char line[SHELL_LINE_MAX];

struct shell_stage {
    int argc;
    char *argv[SHELL_ARGS_MAX + 1];
    char *input;  /* path for `<`, or NULL  */
    char *output; /* path for `>`/`>>`, or NULL */
    bool append;  /* `>>` instead of `>` */
};

/* Parsed words live here; a line is parsed exactly once. */
static char words[SHELL_STAGES_MAX][SHELL_ARGS_MAX][SHELL_LINE_MAX];
static char inputs[SHELL_STAGES_MAX][SHELL_PATH_MAX];
static char outputs[SHELL_STAGES_MAX][SHELL_PATH_MAX];

/* ---- history ------------------------------------------------------------ */

static char history[SHELL_HISTORY_MAX][SHELL_LINE_MAX];
static int history_count;
static int history_next;

static void history_add(const char *text) {
    if (text[0] == '\0') {
        return;
    }
    strlcpy(history[history_next], text, SHELL_LINE_MAX);
    history_next = (history_next + 1) % SHELL_HISTORY_MAX;
    if (history_count < SHELL_HISTORY_MAX) {
        history_count++;
    }
}

static void command_history(void) {
    int first = (history_count < SHELL_HISTORY_MAX)
                    ? 0
                    : history_next; /* oldest surviving entry */
    for (int i = 0; i < history_count; i++) {
        int index = (first + i) % SHELL_HISTORY_MAX;
        printf("  %u  %s\n", (unsigned)(i + 1), history[index]);
    }
}

/* ---- jobs --------------------------------------------------------------- */

/*
 * A job is one command line, which means one process group: every stage of a
 * pipeline is forked into the same group, so the terminal can deliver ^C and
 * ^Z to the whole pipeline at once and `wait` can collect it as a unit.
 *
 * The table is fixed-size and small. A job is removed as soon as it is known to
 * be finished and collected, so the table only holds live work; when it is full
 * a background command is refused rather than silently untracked.
 */
#define SHELL_JOBS_MAX 8
#define SHELL_JOB_PROCS SHELL_STAGES_MAX

enum job_state {
    JOB_FREE = 0,
    JOB_RUNNING,
    JOB_STOPPED,
    JOB_DONE,
};

struct shell_job {
    enum job_state state;
    int id;                        /* the number `jobs` prints */
    int pgid;
    int procs[SHELL_JOB_PROCS];    /* pids not yet collected   */
    int nprocs;
    int last_pid;                  /* the pipeline's last stage */
    int status;                    /* the last stage's status   */
    char command[SHELL_LINE_MAX];
};

static struct shell_job jobs[SHELL_JOBS_MAX];
static int next_job_id = 1;
static int shell_pgid;      /* the shell's own process group */
static bool in_child;       /* execute_builtin() from a forked stage */

static struct shell_job *job_by_id(int id) {
    for (int i = 0; i < SHELL_JOBS_MAX; i++) {
        if (jobs[i].state != JOB_FREE && jobs[i].id == id) {
            return &jobs[i];
        }
    }
    return NULL;
}

static void job_remove(struct shell_job *job) {
    if (job == NULL) {
        return;
    }
    job->state = JOB_FREE;
    job->nprocs = 0;
    job->id = 0;
    job->pgid = 0;
    job->command[0] = '\0';
}

/* The most recently created job, which is what `fg`/`bg` default to. */
static struct shell_job *job_most_recent(void) {
    struct shell_job *best = NULL;
    for (int i = 0; i < SHELL_JOBS_MAX; i++) {
        if (jobs[i].state == JOB_FREE) {
            continue;
        }
        if (best == NULL || jobs[i].id > best->id) {
            best = &jobs[i];
        }
    }
    return best;
}

static struct shell_job *job_add(int pgid, const int *pids, int count,
                                 int last_pid, const char *text) {
    for (int i = 0; i < SHELL_JOBS_MAX; i++) {
        if (jobs[i].state != JOB_FREE) {
            continue;
        }
        struct shell_job *job = &jobs[i];
        job->state = JOB_RUNNING;
        job->id = next_job_id++;
        job->pgid = pgid;
        job->nprocs = (count > SHELL_JOB_PROCS) ? SHELL_JOB_PROCS : count;
        for (int k = 0; k < job->nprocs; k++) {
            job->procs[k] = pids[k];
        }
        job->last_pid = last_pid;
        job->status = 0;
        strlcpy(job->command, text, sizeof(job->command));
        return job;
    }
    return NULL;
}

/* Forget one collected pid in a job. */
static void job_drop_pid(struct shell_job *job, int pid) {
    for (int i = 0; i < job->nprocs; i++) {
        if (job->procs[i] != pid) {
            continue;
        }
        for (int k = i; k + 1 < job->nprocs; k++) {
            job->procs[k] = job->procs[k + 1];
        }
        job->nprocs--;
        return;
    }
}

/*
 * Collect job state changes. `block` selects between waiting (fg) and a single
 * non-blocking sweep (the notification pass before each prompt). Returns the
 * job's state afterwards; a stopped job keeps its remaining processes.
 */
static enum job_state job_poll(struct shell_job *job, bool block) {
    for (;;) {
        if (job->state == JOB_FREE || job->nprocs == 0) {
            if (job->state != JOB_FREE) {
                job->state = JOB_DONE;
            }
            return job->state;
        }

        int options = ECHOS_WUNTRACED | ECHOS_WCONTINUED |
                      (block ? 0 : ECHOS_WNOHANG);
        uint64_t status = 0;
        int pid = waitpid_flags(-job->pgid, &status, options);
        if (pid == 0) {
            return job->state; /* WNOHANG: nothing changed */
        }
        if (pid < 0) {
            if (errno == ECHOS_EINTR) {
                continue;
            }
            /* ECHILD: nothing is left to collect in this group. */
            job->nprocs = 0;
            if (job->state == JOB_RUNNING) {
                job->state = JOB_DONE;
            }
            return job->state;
        }

        if (wifstopped(status)) {
            job->state = JOB_STOPPED;
            return job->state;
        }
        if (wifcontinued(status)) {
            job->state = JOB_RUNNING;
            continue;
        }

        if (pid == job->last_pid) {
            if (wifsignaled(status)) {
                job->status = 128 + wtermsig(status);
            } else {
                job->status = wexitstatus(status);
            }
        }
        job_drop_pid(job, pid);
        if (job->nprocs == 0) {
            job->state = JOB_DONE;
            return job->state;
        }
        if (!block) {
            return job->state;
        }
    }
}

static const char *job_state_text(enum job_state state) {
    switch (state) {
        case JOB_RUNNING: return "Running";
        case JOB_STOPPED: return "Stopped";
        case JOB_DONE: return "Done";
        case JOB_FREE: break;
    }
    return "?";
}

/* Print notifications for jobs that finished or stopped while we were away. */
static void job_notify(void) {
    for (int i = 0; i < SHELL_JOBS_MAX; i++) {
        struct shell_job *job = &jobs[i];
        if (job->state != JOB_RUNNING && job->state != JOB_STOPPED) {
            continue;
        }
        enum job_state before = job->state;
        enum job_state after = job_poll(job, false);
        if (after == before) {
            continue;
        }
        if (after == JOB_DONE) {
            printf("[%d]+ Done     %s\n", job->id, job->command);
            job_remove(job);
        } else if (after == JOB_STOPPED) {
            printf("[%d]+ Stopped  %s\n", job->id, job->command);
        }
    }
}

/* ---- paths -------------------------------------------------------------- */

/*
 * Resolve `input` against the shell's cwd into an absolute, normalised path.
 * Handles ".", "..", repeated slashes and a bare relative name. ".." at the
 * root stays at the root, which is what a read-only tree can honour.
 */
static bool resolve_path(const char *input, char *out, size_t size) {
    char combined[2 * SHELL_PATH_MAX];
    size_t at = 0;

    if (input[0] == '/') {
        for (size_t i = 0; input[i] != '\0' && at + 1 < sizeof(combined); i++) {
            combined[at++] = input[i];
        }
    } else {
        for (size_t i = 0; cwd[i] != '\0' && at + 1 < sizeof(combined); i++) {
            combined[at++] = cwd[i];
        }
        if (at == 0 || combined[at - 1] != '/') {
            if (at + 1 < sizeof(combined)) {
                combined[at++] = '/';
            }
        }
        for (size_t i = 0; input[i] != '\0' && at + 1 < sizeof(combined); i++) {
            combined[at++] = input[i];
        }
    }
    combined[at] = '\0';

    /* Component stack: each entry is the offset in `out` where it starts. */
    size_t stack[32];
    uint32_t depth = 0;
    size_t written = 0;
    out[0] = '\0';

    size_t i = 0;
    while (combined[i] != '\0') {
        while (combined[i] == '/') {
            i++;
        }
        if (combined[i] == '\0') {
            break;
        }
        size_t start = i;
        while (combined[i] != '\0' && combined[i] != '/') {
            i++;
        }
        size_t length = i - start;

        if (length == 1 && combined[start] == '.') {
            continue;
        }
        if (length == 2 && combined[start] == '.' && combined[start + 1] == '.') {
            if (depth > 0) {
                written = stack[--depth];
                out[written] = '\0';
            }
            continue;
        }
        if (depth >= 32 || written + 1 + length >= size) {
            return false; /* too deep or too long: refuse, never truncate */
        }
        stack[depth++] = written;
        out[written++] = '/';
        for (size_t k = 0; k < length; k++) {
            out[written++] = combined[start + k];
        }
        out[written] = '\0';
    }

    if (written == 0) {
        if (size < 2) {
            return false;
        }
        out[0] = '/';
        out[1] = '\0';
    }
    return true;
}

/* True when `path` is an existing directory. */
static bool is_directory(const char *path) {
    int fd = opendir(path);
    if (fd < 0) {
        return false;
    }
    close(fd);
    return true;
}

/*
 * Diagnostics for a command that will be a child process: they belong on
 * standard error, which is not redirected into a pipe, so `nosuch | cat` still
 * reports the failure on the console instead of writing it into the pipeline.
 */
static void complain(const char *text) {
    if (text != NULL) {
        (void)write(ECHOS_FD_STDERR, text, strlen(text));
    }
}

static void complain_line(const char *text) {
    complain(text);
    complain("\n");
}

/* Unsigned decimal, for a diagnostic that has to quote a number. */
static void complain_uint(uint64_t value) {
    char digits[21];
    size_t at = sizeof(digits);
    do {
        digits[--at] = (char)('0' + value % 10);
        value /= 10;
    } while (value != 0);
    (void)write(ECHOS_FD_STDERR, digits + at, sizeof(digits) - at);
}

/* ---- built-ins ---------------------------------------------------------- */

static void command_help(void) {
    print_line("Built-ins:");
    print_line("  help            this text");
    print_line("  clear           clear the console");
    print_line("  echo [words]    print the words");
    print_line("  pwd             print the working directory");
    print_line("  ls [path]       list a directory");
    print_line("  cat [file]      print a file, or stdin when no file is given");
    print_line("  cd [path]       change the working directory");
    print_line("  history         the last few commands");
    print_line("  ps              list processes");
    print_line("  mem             memory statistics");
    print_line("  uptime          time since boot");
    print_line("  jobs            background and stopped jobs");
    print_line("  fg [%n]         bring a job to the foreground");
    print_line("  bg [%n]         continue a stopped job in the background");
    print_line("  wait            wait for every running job");
    print_line("  exit            leave the shell");
    print_line("Quote arguments, use $NAME, pipe with | and redirect with < > >>.");
    print_line("Append & to run a job in the background; ^Z stops it, ^C kills it.");
    print_line("Anything else runs $PATH/<NAME>.ELF, or a path containing /.");
}

static void command_echo(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (i > 1) {
            print(" ");
        }
        print(argv[i]);
    }
    print("\n");
}

static int command_ls(int argc, char **argv) {
    char path[SHELL_PATH_MAX];
    const char *target = (argc > 1) ? argv[1] : ".";
    if (!resolve_path(target, path, sizeof(path))) {
        print_line("ls: path too long");
        return 1;
    }

    int fd = opendir(path);
    if (fd < 0) {
        printf("ls: %s: not a directory or not found\n", path);
        return 1;
    }

    struct echos_dirent entry;
    int result = 0;
    while ((result = readdir(fd, &entry)) == 1) {
        if (entry.type == ECHOS_DIRENT_DIRECTORY) {
            printf("  <dir>  %s\n", entry.name);
        } else {
            print("  ");
            print_uint(entry.size);
            print("  ");
            print_line(entry.name);
        }
    }
    if (result < 0) {
        print_line("ls: read error");
    }
    close(fd);
    return (result < 0) ? 1 : 0;
}

static int copy_stream(int fd) {
    char buffer[SYS_READ_MAX];
    for (;;) {
        ssize_t got = read(fd, buffer, sizeof(buffer));
        if (got < 0) {
            print_line("cat: read error");
            return 1;
        }
        if (got == 0) {
            return 0;
        }
        if (write(ECHOS_FD_STDOUT, buffer, (size_t)got) < 0) {
            print_line("cat: write error");
            return 1;
        }
    }
}

static int command_cat(int argc, char **argv) {
    if (argc < 2) {
        /* `cat < file` and `... | cat` both use the standard input stream. */
        return copy_stream(ECHOS_FD_STDIN);
    }
    char path[SHELL_PATH_MAX];
    if (!resolve_path(argv[1], path, sizeof(path))) {
        print_line("cat: path too long");
        return 1;
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        printf("cat: %s: cannot open\n", path);
        return 1;
    }
    int status = copy_stream(fd);
    close(fd);
    return status;
}

static int command_cd(int argc, char **argv) {
    char path[SHELL_PATH_MAX];
    const char *target = (argc > 1) ? argv[1] : "/";
    if (!resolve_path(target, path, sizeof(path))) {
        print_line("cd: path too long");
        return 1;
    }
    if (!is_directory(path)) {
        printf("cd: %s: not a directory\n", path);
        return 1;
    }
    strlcpy(cwd, path, sizeof(cwd));
    return 0;
}

static void command_ps(void) {
    print_line("  PID  PPID  STATE    NAME");
    struct echos_procinfo info;
    /* The kernel reports 0 past the end; PROCESS_MAX is the hard bound. */
    for (unsigned index = 0; index < 64; index++) {
        int result = getinfo(index, &info);
        if (result < 0) {
            print_line("ps: information unavailable");
            break;
        }
        if (result == 0) {
            break;
        }
        printf("  %u", (unsigned)info.pid);
        printf("  %u", (unsigned)info.ppid);
        printf("  %s", process_state_name(info.state));
        printf("  %s", info.name);
        print("\n");
    }
}

static void command_mem(void) {
    struct echos_meminfo info;
    if (meminfo(&info) < 0) {
        print_line("mem: unavailable");
        return;
    }
    printf("frames : %u total, %u free\n", (unsigned)info.frames_total,
           (unsigned)info.frames_free);
    printf("user   : %u frames in %u address spaces\n",
           (unsigned)info.user_frames, (unsigned)info.user_spaces);
    printf("heap   : %u used, %u free\n", (unsigned)info.heap_used,
           (unsigned)info.heap_free);
    printf("objects: %u processes, %u threads\n", (unsigned)info.processes,
           (unsigned)info.threads);
}

static void command_uptime(void) {
    uint64_t ticks = getticks();
    uint64_t hz = ECHOS_TIMER_HZ;
    printf("up %u.%u s (%u ticks at %u Hz)\n", (unsigned)(ticks / hz),
           (unsigned)((ticks % hz) * 100 / hz), (unsigned)ticks, (unsigned)hz);
}

/* ---- job built-ins ------------------------------------------------------ */

/* Decimal argument, or -1 when it is not a plain positive number. */
static int parse_job_number(const char *text) {
    if (text == NULL || *text == '\0') {
        return -1;
    }
    int value = 0;
    for (const char *at = text; *at != '\0'; at++) {
        if (*at < '0' || *at > '9') {
            return -1;
        }
        value = value * 10 + (*at - '0');
        if (value > 100000) {
            return -1;
        }
    }
    return value;
}

static void command_jobs(void) {
    bool any = false;
    for (int i = 0; i < SHELL_JOBS_MAX; i++) {
        struct shell_job *job = &jobs[i];
        if (job->state != JOB_RUNNING && job->state != JOB_STOPPED) {
            continue;
        }
        /*
         * A job that finished while the prompt was idle is reported here, not
         * silently forgotten: the notification pass only runs when the shell
         * gets control back, and `jobs` is a place it certainly has it.
         */
        (void)job_poll(job, false);
        if (job->state == JOB_DONE) {
            printf("[%d]+ Done     %s\n", job->id, job->command);
            job_remove(job);
            continue;
        }
        printf("[%d]+ %-8s %s\n", job->id, job_state_text(job->state),
               job->command);
        any = true;
    }
    if (!any) {
        print_line("no jobs");
    }
}

/* Resolve `fg`/`bg`'s argument: an explicit %N or job number, else the newest. */
static struct shell_job *job_argument(int argc, char **argv) {
    if (argc > 1) {
        const char *text = argv[1];
        if (*text == '%') {
            text++;
        }
        int id = parse_job_number(text);
        if (id < 0) {
            printf("%s: %s: not a job number\n", argv[0], argv[1]);
            return NULL;
        }
        struct shell_job *job = job_by_id(id);
        if (job == NULL) {
            printf("%s: %s: no such job\n", argv[0], argv[1]);
        }
        return job;
    }
    struct shell_job *job = job_most_recent();
    if (job == NULL) {
        printf("%s: no current job\n", argv[0]);
    }
    return job;
}

static int command_fg(int argc, char **argv) {
    if (in_child) {
        print_line("fg: only the shell itself can move a job to the "
                   "foreground");
        return 1;
    }
    struct shell_job *job = job_argument(argc, argv);
    if (job == NULL) {
        return 1;
    }
    if (job->state == JOB_DONE) {
        printf("[%d]+ Done     %s\n", job->id, job->command);
        job_remove(job);
        return 1;
    }

    /*
     * The order matters: the terminal goes to the job first, then SIGCONT, so
     * the continued process never reads input that still belongs to the shell.
     */
    if (tcsetpgrp(ECHOS_FD_STDIN, job->pgid) < 0) {
        printf("fg: cannot give the terminal to process group %d\n",
               job->pgid);
    }
    print_line(job->command);
    if (job->state == JOB_STOPPED) {
        kill(-job->pgid, SIGCONT);
        job->state = JOB_RUNNING;
    }

    (void)job_poll(job, true);
    tcsetpgrp(ECHOS_FD_STDIN, shell_pgid);

    int status = job->status;
    if (job->state == JOB_DONE) {
        printf("[%d]+ Done     %s\n", job->id, job->command);
        job_remove(job);
    } else if (job->state == JOB_STOPPED) {
        printf("\n[%d]+ Stopped  %s\n", job->id, job->command);
        status = 128 + SIGTSTP;
    }
    return status;
}

static int command_bg(int argc, char **argv) {
    if (in_child) {
        print_line("bg: only the shell itself can continue a job");
        return 1;
    }
    struct shell_job *job = job_argument(argc, argv);
    if (job == NULL) {
        return 1;
    }
    if (job->state == JOB_DONE) {
        printf("[%d]+ Done     %s\n", job->id, job->command);
        job_remove(job);
        return 1;
    }
    if (job->state == JOB_RUNNING) {
        printf("[%d]+ already running\n", job->id);
        return 0;
    }
    /*
     * A background job keeps the terminal away from it: it was stopped because
     * it read from a terminal it did not own, and continuing it does not change
     * that, so a second read stops it again -- which is the correct behaviour.
     */
    if (kill(-job->pgid, SIGCONT) < 0) {
        printf("bg: cannot continue process group %d\n", job->pgid);
        return 1;
    }
    job->state = JOB_RUNNING;
    printf("[%d]+ %s &\n", job->id, job->command);
    return 0;
}

static int command_wait(void) {
    int status = 0;
    for (;;) {
        bool waited = false;
        for (int i = 0; i < SHELL_JOBS_MAX; i++) {
            struct shell_job *job = &jobs[i];
            if (job->state != JOB_RUNNING) {
                continue;
            }
            waited = true;
            (void)job_poll(job, true);
            if (job->state == JOB_DONE) {
                printf("[%d]+ Done     %s\n", job->id, job->command);
                status = job->status;
                job_remove(job);
            } else if (job->state == JOB_STOPPED) {
                printf("[%d]+ Stopped  %s\n", job->id, job->command);
            }
        }
        if (!waited) {
            break;
        }
    }
    return status;
}

/* ---- command parsing ---------------------------------------------------- */

static bool name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

/*
 * Expand the `$NAME` at *cursor (quoted or not -- the rule is the same in both,
 * which is why it lives here once). An unset variable contributes nothing, a
 * `$` with no name after it is a literal dollar sign, and a quoted value is
 * never split again. Returns false when the result does not fit.
 */
static bool expand_variable(char **cursor, char *out, size_t size,
                            size_t *written) {
    char *at = *cursor + 1; /* just past the '$' */
    char name[32];
    size_t name_length = 0;

    while (name_char(*at)) {
        if (name_length + 1 >= sizeof(name)) {
            return false;
        }
        name[name_length++] = *at++;
    }

    if (name_length == 0) {
        if (*written + 1 >= size) {
            return false;
        }
        out[(*written)++] = '$';
        *cursor = at;
        return true;
    }

    name[name_length] = '\0';
    const char *value = getenv(name);
    if (value != NULL) {
        for (size_t i = 0; value[i] != '\0'; i++) {
            if (*written + 1 >= size) {
                return false;
            }
            out[(*written)++] = value[i];
        }
    }
    *cursor = at;
    return true;
}

/*
 * Parse one word: quotes, escapes and `$NAME`. Returns false on an
 * unterminated quote, a trailing escape or a word that does not fit.
 */
static bool parse_word(char **cursor, char *out, size_t size) {
    char *at = *cursor;
    size_t written = 0;

    while (*at != '\0' && *at != ' ' && *at != '\t' && *at != '|' &&
           *at != '<' && *at != '>' && *at != '&') {
        if (*at == '\'') {
            at++;
            while (*at != '\0' && *at != '\'') {
                if (written + 1 >= size) {
                    return false;
                }
                out[written++] = *at++;
            }
            if (*at != '\'') {
                return false; /* unterminated */
            }
            at++;
            continue;
        }
        if (*at == '"') {
            at++;
            while (*at != '\0' && *at != '"') {
                if (*at == '\\' && (at[1] == '"' || at[1] == '\\' ||
                                     at[1] == '$')) {
                    at++;
                    if (written + 1 >= size) {
                        return false;
                    }
                    out[written++] = *at++;
                    continue;
                }
                if (*at == '$') {
                    if (!expand_variable(&at, out, size, &written)) {
                        return false;
                    }
                    continue;
                }
                if (written + 1 >= size) {
                    return false;
                }
                out[written++] = *at++;
            }
            if (*at != '"') {
                return false; /* unterminated */
            }
            at++;
            continue;
        }
        if (*at == '\\') {
            at++;
            if (*at == '\0') {
                return false; /* trailing escape */
            }
            if (written + 1 >= size) {
                return false;
            }
            out[written++] = *at++;
            continue;
        }
        if (*at == '$') {
            if (!expand_variable(&at, out, size, &written)) {
                return false;
            }
            continue;
        }
        if (written + 1 >= size) {
            return false;
        }
        out[written++] = *at++;
    }

    out[written] = '\0';
    *cursor = at;
    return true;
}

static void skip_blanks(char **cursor) {
    while (**cursor == ' ' || **cursor == '\t') {
        (*cursor)++;
    }
}

/*
 * Split one line into stages. Returns the stage count, or -1 after printing a
 * description of the syntax error. The line is consumed, not kept.
 */
static int parse_line(char *text, struct shell_stage *stages,
                      bool *background) {
    char *at = text;
    int count = 0;

    *background = false;

    for (;;) {
        if (count >= SHELL_STAGES_MAX) {
            printf("shell: at most %u pipeline stages are supported\n",
                   (unsigned)SHELL_STAGES_MAX);
            return -1;
        }
        struct shell_stage *stage = &stages[count];
        stage->argc = 0;
        stage->input = NULL;
        stage->output = NULL;
        stage->append = false;
        stage->argv[0] = NULL;

        for (;;) {
            skip_blanks(&at);
            if (*at == '\0' || *at == '|') {
                break;
            }
            if (*at == '&') {
                /*
                 * `&` is an operator only where a word could start, so a
                 * quoted or escaped '&' is an ordinary character: parse_word()
                 * consumes those before this code sees them.
                 */
                at++;
                if (*at == '&') {
                    print_line("shell: '&&' is not supported; use two lines");
                    return -1;
                }
                *background = true;
                skip_blanks(&at);
                if (*at != '\0') {
                    print_line("shell: '&' must end the command line");
                    return -1;
                }
                break;
            }
            if (*at == '>') {
                /*
                 * `>` and `>>` are separate words: the parser stops a word
                 * at '>', so `echo hi>f` splits the same way the operator
                 * does when it is surrounded by blanks.
                 */
                at++;
                bool append = false;
                if (*at == '>') {
                    append = true;
                    at++;
                }
                skip_blanks(&at);
                if (stage->output != NULL) {
                    print_line("shell: only one output redirect per command");
                    return -1;
                }
                if (!parse_word(&at, outputs[count], sizeof(outputs[count])) ||
                    outputs[count][0] == '\0') {
                    print_line("shell: > needs a file name");
                    return -1;
                }
                stage->output = outputs[count];
                stage->append = append;
                continue;
            }
            if (*at == '<') {
                at++;
                skip_blanks(&at);
                if (stage->input != NULL) {
                    print_line("shell: only one input redirect per command");
                    return -1;
                }
                if (!parse_word(&at, inputs[count], sizeof(inputs[count])) ||
                    inputs[count][0] == '\0') {
                    print_line("shell: < needs a file name");
                    return -1;
                }
                stage->input = inputs[count];
                continue;
            }
            if (stage->argc >= SHELL_ARGS_MAX) {
                printf("shell: at most %u arguments are supported\n",
                       (unsigned)SHELL_ARGS_MAX);
                return -1;
            }
            if (!parse_word(&at, words[count][stage->argc],
                            sizeof(words[count][stage->argc]))) {
                print_line("shell: unmatched quote, trailing escape or word "
                           "too long");
                return -1;
            }
            stage->argv[stage->argc] = words[count][stage->argc];
            stage->argc++;
            stage->argv[stage->argc] = NULL;
        }

        if (stage->argc == 0) {
            print_line("shell: empty command in the pipeline");
            return -1;
        }
        count++;

        if (*at == '|') {
            at++;
            continue;
        }
        break;
    }
    return count;
}

/* ---- external commands --------------------------------------------------- */

/*
 * Command lookup: a bare name becomes $PATH/<UPPERCASE>.ELF, and a name that
 * contains a '/' is a path, resolved against the working directory. Every
 * result is absolute because exec() requires it, and an over-long path is
 * refused instead of silently truncated into a different file.
 */
static bool lookup_command(const char *name, char *out, size_t size) {
    if (name[0] == '/') {
        size_t length = strlen(name);
        if (length + 1 > size) {
            return false;
        }
        strlcpy(out, name, size);
        return true;
    }
    const char *slash = NULL;
    for (const char *cursor = name; *cursor != '\0'; cursor++) {
        if (*cursor == '/') {
            slash = cursor;
            break;
        }
    }
    if (slash != NULL) {
        return resolve_path(name, out, size);
    }
    const char *path = getenv("PATH");
    if (path == NULL) {
        path = "/BIN";
    }
    size_t at = 0;
    for (size_t i = 0; path[i] != '\0' && at + 1 < size; i++) {
        out[at++] = path[i];
    }
    if (at == 0 || out[at - 1] != '/') {
        if (at + 1 < size) {
            out[at++] = '/';
        }
    }
    for (size_t i = 0; name[i] != '\0' && at + 1 < size; i++) {
        char c = name[i];
        if (c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
        out[at++] = c;
    }
    const char suffix[] = ".ELF";
    for (size_t i = 0; suffix[i] != '\0' && at + 1 < size; i++) {
        out[at++] = suffix[i];
    }
    out[at] = '\0';
    return at != 0;
}

/*
 * Built-in dispatch. Returns the command's status, or -2 when the name is not
 * a built-in (the caller then resolves it as an external program).
 */
static int execute_builtin(int argc, char **argv) {
    const char *name = argv[0];
    if (strcmp(name, "help") == 0) {
        command_help();
        return 0;
    }
    if (strcmp(name, "clear") == 0) {
        console_clear();
        return 0;
    }
    if (strcmp(name, "echo") == 0) {
        command_echo(argc, argv);
        return 0;
    }
    if (strcmp(name, "pwd") == 0) {
        print_line(cwd);
        return 0;
    }
    if (strcmp(name, "ls") == 0) {
        return command_ls(argc, argv);
    }
    if (strcmp(name, "cat") == 0) {
        return command_cat(argc, argv);
    }
    if (strcmp(name, "cd") == 0) {
        return command_cd(argc, argv);
    }
    if (strcmp(name, "history") == 0) {
        command_history();
        return 0;
    }
    if (strcmp(name, "ps") == 0) {
        command_ps();
        return 0;
    }
    if (strcmp(name, "mem") == 0) {
        command_mem();
        return 0;
    }
    if (strcmp(name, "uptime") == 0) {
        command_uptime();
        return 0;
    }
    if (strcmp(name, "true") == 0) {
        return 0;
    }
    if (strcmp(name, "false") == 0) {
        return 1;
    }
    if (strcmp(name, "jobs") == 0) {
        command_jobs();
        return 0;
    }
    if (strcmp(name, "fg") == 0) {
        return command_fg(argc, argv);
    }
    if (strcmp(name, "bg") == 0) {
        return command_bg(argc, argv);
    }
    if (strcmp(name, "wait") == 0) {
        return command_wait();
    }
    if (strcmp(name, "exit") == 0) {
        exit(0);
    }
    return -2;
}

/* Run one stage in a freshly forked child and exit with its status. */
static __attribute__((noreturn)) void run_stage_child(struct shell_stage *stage,
                                                       int read_fd,
                                                       int write_fd,
                                                       int pipe_fds[][2],
                                                       int pipe_count) {
    if (read_fd >= 0 && dup2(read_fd, ECHOS_FD_STDIN) < 0) {
        complain_line("shell: cannot connect the pipe input");
        exit(1);
    }
    if (write_fd >= 0 && dup2(write_fd, ECHOS_FD_STDOUT) < 0) {
        complain_line("shell: cannot connect the pipe output");
        exit(1);
    }

    if (stage->input != NULL) {
        char path[SHELL_PATH_MAX];
        if (!resolve_path(stage->input, path, sizeof(path))) {
            complain_line("shell: path too long");
            exit(1);
        }
        int fd = open(path, O_RDONLY);
        if (fd < 0) {
            complain("shell: ");
            complain(path);
            complain_line(": cannot open");
            exit(1);
        }
        if (dup2(fd, ECHOS_FD_STDIN) < 0) {
            complain("shell: ");
            complain(path);
            complain_line(": cannot redirect input");
            close(fd);
            exit(1);
        }
        close(fd);
    }

    /*
     * Output redirection is applied after the pipe is connected, so a stage
     * that has both sends its output to the file: `cat | cat > out` writes
     * the pipeline's result to out. A file that cannot be created is a
     * failure of the stage, and the command is not run at all.
     */
    if (stage->output != NULL) {
        char path[SHELL_PATH_MAX];
        if (!resolve_path(stage->output, path, sizeof(path))) {
            complain_line("shell: path too long");
            exit(1);
        }
        int flags = O_WRONLY | O_CREAT | (stage->append ? O_APPEND : O_TRUNC);
        int fd = open(path, flags);
        if (fd < 0) {
            complain("shell: ");
            complain(path);
            complain(": cannot create");
            complain_line("");
            exit(1);
        }
        if (dup2(fd, ECHOS_FD_STDOUT) < 0) {
            complain("shell: ");
            complain(path);
            complain_line(": cannot redirect output");
            close(fd);
            exit(1);
        }
        close(fd);
    }

    for (int i = 0; i < pipe_count; i++) {
        close(pipe_fds[i][0]);
        close(pipe_fds[i][1]);
    }

    /* Job-table built-ins cannot work in a forked stage; make that explicit. */
    in_child = true;
    int status = execute_builtin(stage->argc, stage->argv);
    if (status != -2) {
        exit(status);
    }

    char path[SHELL_PATH_MAX];
    if (!lookup_command(stage->argv[0], path, sizeof(path))) {
        complain_line("shell: command path too long");
        exit(127);
    }
    /* argv[0] is the resolved path; every parsed word follows it. A stage has
     * at most SHELL_ARGS_MAX words, so this array always ends in a NUL. */
    char *child_argv[SHELL_ARGS_MAX + 1];
    child_argv[0] = path;
    int count = 1;
    for (int i = 1; i < stage->argc; i++) {
        child_argv[count++] = stage->argv[i];
    }
    child_argv[count] = NULL;
    execv(path, child_argv);

    complain("shell: ");
    complain(path);
    complain(": cannot execute (");
    complain_uint((uint64_t)errno);
    complain_line(")");
    exit(127);
}

/* Name-only check, so dispatch can decide without running the command twice. */
static bool is_builtin_name(const char *name) {
    static const char *const names[] = {
        "help", "clear", "echo",  "pwd",   "ls",   "cat",   "cd",
        "history", "ps", "mem", "uptime", "jobs", "fg",   "bg",
        "wait",    "true", "false", "exit",
    };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(name, names[i]) == 0) {
            return true;
        }
    }
    return false;
}

/*
 * Execute a parsed line. A single built-in without redirection runs in the
 * shell itself so `cd` and shell state persist; everything else runs in child
 * processes so pipelines and redirection behave like a real shell.
 * Returns the last stage's status.
 */
/*
 * Collect a group with no job slot to track it in. Never leaves a zombie
 * behind: the table being full must not turn into an unreaped child.
 */
static int wait_group_untracked(int pgid, int last_pid) {
    int status = 1;
    for (;;) {
        uint64_t raw = 0;
        int pid = waitpid_flags(-pgid, &raw, 0);
        if (pid < 0) {
            if (errno == ECHOS_EINTR) {
                continue;
            }
            break;
        }
        if (pid == last_pid) {
            status = wifsignaled(raw) ? 128 + wtermsig(raw) : wexitstatus(raw);
        }
    }
    return status;
}

/*
 * Execute a parsed line as a job. A single built-in without redirection runs in
 * the shell itself so `cd` and shell state persist; every other command is a
 * job: one process group, one entry in the job table, one terminal hand-over.
 *
 * A pipeline is one job, not N: every stage is forked into the group led by the
 * first stage, the terminal's foreground group is set once, and ^C therefore
 * reaches every stage. Background execution is the same code path with the
 * terminal and the wait left out.
 */
static int run_stages(struct shell_stage *stages, int count, bool background,
                      const char *text) {
    if (!background && count == 1 && stages[0].input == NULL &&
        stages[0].output == NULL && is_builtin_name(stages[0].argv[0])) {
        return execute_builtin(stages[0].argc, stages[0].argv);
    }

    int pipe_fds[SHELL_STAGES_MAX - 1][2];
    int pipe_count = count - 1;
    for (int i = 0; i < pipe_count; i++) {
        if (pipe(pipe_fds[i]) < 0) {
            print_line("shell: cannot create a pipe");
            while (--i >= 0) {
                close(pipe_fds[i][0]);
                close(pipe_fds[i][1]);
            }
            return 1;
        }
    }

    int pids[SHELL_STAGES_MAX];
    int started = 0;
    int pgid = 0;
    for (int i = 0; i < count; i++) {
        int read_fd = (i > 0) ? pipe_fds[i - 1][0] : -1;
        int write_fd = (i < count - 1) ? pipe_fds[i][1] : -1;
        int pid = fork();
        if (pid < 0) {
            print_line("shell: fork failed");
            break;
        }
        if (pid == 0) {
            /*
             * Both sides call setpgid(): the child before it execs, the parent
             * right after fork(). Whoever runs first wins and the other call is
             * a no-op, which is the standard way to close the window in which
             * an exec'd program would be in the shell's group.
             */
            setpgid(0, pgid);
            run_stage_child(&stages[i], read_fd, write_fd, pipe_fds,
                            pipe_count);
        }
        if (pgid == 0) {
            pgid = pid;
        }
        setpgid(pid, pgid);
        pids[started++] = pid;
    }

    for (int i = 0; i < pipe_count; i++) {
        close(pipe_fds[i][0]);
        close(pipe_fds[i][1]);
    }

    if (started == 0) {
        return 1;
    }
    int last_pid = pids[started - 1];

    if (!background && tcsetpgrp(ECHOS_FD_STDIN, pgid) < 0) {
        /* Not fatal: a shell without a terminal still runs jobs. */
    }

    struct shell_job *job = job_add(pgid, pids, started, last_pid, text);
    if (background) {
        if (job == NULL) {
            print_line("shell: job table is full");
            return 1;
        }
        printf("[%d] %d\n", job->id, pgid);
        return 0;
    }

    int status;
    bool last_is_builtin = is_builtin_name(stages[count - 1].argv[0]);
    if (job == NULL) {
        status = wait_group_untracked(pgid, last_pid);
        tcsetpgrp(ECHOS_FD_STDIN, shell_pgid);
        if (started == count) {
            printf("shell: process %u exited %u\n", (unsigned)last_pid,
                   (unsigned)status);
        }
        return (started == count) ? status : 1;
    }

    (void)job_poll(job, true);
    status = job->status;
    bool stopped = (job->state == JOB_STOPPED);
    tcsetpgrp(ECHOS_FD_STDIN, shell_pgid);

    if (stopped) {
        printf("\n[%d]+ Stopped  %s\n", job->id, job->command);
        status = 128 + SIGTSTP;
    } else {
        /*
         * The pipeline's status is the last stage's, like a job-aware shell. A
         * single built-in is not a job and prints nothing extra.
         */
        if (count > 1 || !last_is_builtin) {
            printf("shell: process %u exited %u\n", (unsigned)last_pid,
                   (unsigned)status);
        }
        job_remove(job);
    }
    return (started == count) ? status : 1;
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    strlcpy(cwd, "/", sizeof(cwd));

    /*
     * Job control starts with the shell owning its own session and the
     * terminal: a shell that stayed in whatever session launched it could not
     * hand the terminal to a job, and ^C would reach the wrong process group.
     * Both calls are allowed to fail -- a shell spawned by `shell -c` has no
     * terminal to claim -- and the shell keeps working either way.
     */
    (void)setsid();
    shell_pgid = getpgrp();
    if (tcsetpgrp(ECHOS_FD_STDIN, shell_pgid) < 0) {
        /* No controlling terminal; foreground work still runs, just without
         * terminal hand-over. */
    }

    /*
     * The shell must survive the signals it forwards. SIGINT and SIGQUIT are
     * generated for the foreground group and the shell is not in it, but a
     * shell that was put in the background itself would still be stopped by
     * SIGTTIN/SIGTTOU, so those are ignored as well.
     */
    (void)signal(SIGINT, SIG_IGN);
    (void)signal(SIGQUIT, SIG_IGN);
    (void)signal(SIGTSTP, SIG_IGN);
    (void)signal(SIGTTOU, SIG_IGN);
    (void)signal(SIGTTIN, SIG_IGN);

    /*
     * Non-interactive mode: `shell -c "command"`. The kernel's boot test uses
     * it so a shell command can be verified without injecting keystrokes. The
     * exit status is the command's, so a failed command is visible to the
     * parent instead of being printed and forgotten.
     */
    if (argc >= 3 && strcmp(argv[1], "-c") == 0) {
        char buffer[SHELL_LINE_MAX];
        if (strlen(argv[2]) >= sizeof(buffer)) {
            print_line("shell: command too long");
            return 2;
        }
        strlcpy(buffer, argv[2], sizeof(buffer));
        struct shell_stage stages[SHELL_STAGES_MAX];
        bool background = false;
        int count = parse_line(buffer, stages, &background);
        if (count < 0) {
            return 2;
        }
        int status = run_stages(stages, count, background, buffer);
        return (status < 0) ? 1 : status;
    }
    if (argc == 2 && strcmp(argv[1], "-c") == 0) {
        print_line("shell: -c needs a command");
        return 2;
    }

    print_line("EchOS shell. Type help for the command list.");

    for (;;) {
        /* Report jobs that finished or stopped while the prompt was idle. */
        job_notify();
        printf("echos:%s> ", cwd);
        ssize_t got = read(ECHOS_FD_STDIN, line, sizeof(line) - 1);
        if (got <= 0) {
            /*
             * A read returns 0 only at end of input, which the console never
             * signals; a negative value means the buffered read failed. Either
             * way, say so instead of spinning on the prompt.
             */
            print_line("");
            print_line("shell: input closed");
            return 1;
        }
        line[got] = '\0';
        /* Drop the trailing newline (and a stray \r) from the line. */
        while (got > 0 && (line[got - 1] == '\n' || line[got - 1] == '\r')) {
            line[--got] = '\0';
        }
        if (line[0] == '\0') {
            continue;
        }

        if (strcmp(line, "exit") == 0) {
            print_line("bye");
            return 0;
        }

        struct shell_stage stages[SHELL_STAGES_MAX];
        char saved[SHELL_LINE_MAX];
        strlcpy(saved, line, sizeof(saved));
        bool background = false;
        int count = parse_line(line, stages, &background);
        if (count < 0) {
            continue;
        }
        int status = run_stages(stages, count, background, saved);
        (void)status;
        history_add(saved);
    }
}
