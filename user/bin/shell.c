/*
 * EchOS — the native shell.
 *
 * This is an ordinary ring-3 ELF64 program: the kernel loads it like any other
 * application, and everything it does goes through syscalls. There is no
 * command parsing in the kernel.
 *
 * Built-ins are implemented here (cd and pwd need shell state, echo and help
 * are text, and clear/ps/mem/uptime use the corresponding syscalls); any other
 * command is a real executable: the shell forks, the child execs the program
 * and the parent waits for it, printing the exit status. A bare name is looked
 * up in $PATH as NAME.ELF, an argument containing '/' is used as given.
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>
#include <echos/types.h>
#include <echos/abi.h>

#define SHELL_LINE_MAX 128
#define SHELL_ARGS_MAX 8
#define SHELL_PATH_MAX 128

static char cwd[SHELL_PATH_MAX];
static char line[SHELL_LINE_MAX];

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

/* ---- output helpers ----------------------------------------------------- */

static void print_size(uint64_t bytes) {
    print_uint(bytes);
}

/* ---- built-ins ---------------------------------------------------------- */

static void command_help(void) {
    print_line("Built-ins:");
    print_line("  help            this text");
    print_line("  clear           clear the console");
    print_line("  echo [words]    print the words");
    print_line("  pwd             print the working directory");
    print_line("  ls [path]       list a directory");
    print_line("  cat <file>      print a file");
    print_line("  cd [path]       change the working directory");
    print_line("  ps              list processes");
    print_line("  mem             memory statistics");
    print_line("  uptime          time since boot");
    print_line("  exit            leave the shell");
    print_line("Anything else runs /BIN/<NAME>.ELF (or an absolute path).");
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

static void command_ls(int argc, char **argv) {
    char path[SHELL_PATH_MAX];
    const char *target = (argc > 1) ? argv[1] : ".";
    if (!resolve_path(target, path, sizeof(path))) {
        print_line("ls: path too long");
        return;
    }

    int fd = opendir(path);
    if (fd < 0) {
        printf("ls: %s: not a directory or not found\n", path);
        return;
    }

    struct echos_dirent entry;
    int result = 0;
    while ((result = readdir(fd, &entry)) == 1) {
        if (entry.type == ECHOS_DIRENT_DIRECTORY) {
            printf("  <dir>  %s\n", entry.name);
        } else {
            print("  ");
            print_size(entry.size);
            print("  ");
            print_line(entry.name);
        }
    }
    if (result < 0) {
        print_line("ls: read error");
    }
    close(fd);
}

static void command_cat(int argc, char **argv) {
    if (argc < 2) {
        print_line("cat: missing file name");
        return;
    }
    char path[SHELL_PATH_MAX];
    if (!resolve_path(argv[1], path, sizeof(path))) {
        print_line("cat: path too long");
        return;
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        printf("cat: %s: cannot open\n", path);
        return;
    }

    char buffer[SYS_READ_MAX];
    for (;;) {
        ssize_t got = read(fd, buffer, sizeof(buffer));
        if (got < 0) {
            print_line("cat: read error");
            break;
        }
        if (got == 0) {
            break;
        }
        ssize_t written = write(ECHOS_FD_STDOUT, buffer, (size_t)got);
        if (written < 0) {
            print_line("cat: write error");
            break;
        }
    }
    close(fd);
}

static void command_cd(int argc, char **argv) {
    char path[SHELL_PATH_MAX];
    const char *target = (argc > 1) ? argv[1] : "/";
    if (!resolve_path(target, path, sizeof(path))) {
        print_line("cd: path too long");
        return;
    }
    if (!is_directory(path)) {
        printf("cd: %s: not a directory\n", path);
        return;
    }
    strlcpy(cwd, path, sizeof(cwd));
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

/* ---- external commands --------------------------------------------------- */

/* PATH lookup: a bare name becomes /BIN/<UPPERCASE>.ELF. */
static bool lookup_command(const char *name, char *out, size_t size) {
    if (name[0] == '/') {
        strlcpy(out, name, size);
        return true;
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
 * Run a program: fork, in the child exec it, in the parent wait for it. The
 * exit status is printed for the foreground command, like a real shell.
 * Returns the child's status, or -1 when it could not be started.
 */
static int run_program(char *const argv[], int argc) {
    char path[SHELL_PATH_MAX];
    if (!lookup_command(argv[0], path, sizeof(path))) {
        print_line("shell: command path too long");
        return -1;
    }

    int pid = fork();
    if (pid < 0) {
        print_line("shell: fork failed");
        return -1;
    }
    if (pid == 0) {
        char *child_argv[SHELL_ARGS_MAX + 1];
        child_argv[0] = path;
        int count = 1;
        for (int i = 1; i < argc && count < SHELL_ARGS_MAX; i++) {
            child_argv[count++] = argv[i];
        }
        child_argv[count] = NULL;
        execv(path, child_argv);

        /* exec failed: say why and exit with a status the parent can see. */
        printf("shell: %s: cannot execute (%d)\n", path, errno);
        exit(127);
    }

    uint64_t status = 0;
    int collected = waitpid(pid, &status);
    if (collected < 0) {
        print_line("shell: wait failed");
        return -1;
    }
    if (status == (uint64_t)-1) {
        print_line("shell: process killed by a fault");
    } else {
        printf("shell: process %u exited %u\n", (unsigned)collected,
               (unsigned)status);
    }
    return (int)status;
}

/* ---- command dispatch ---------------------------------------------------- */

static int execute(int argc, char **argv) {
    if (argc == 0) {
        return 0;
    }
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
        command_ls(argc, argv);
        return 0;
    }
    if (strcmp(name, "cat") == 0) {
        command_cat(argc, argv);
        return 0;
    }
    if (strcmp(name, "cd") == 0) {
        command_cd(argc, argv);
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
    if (strcmp(name, "exit") == 0) {
        return -1; /* the caller leaves the loop */
    }
    return run_program(argv, argc);
}

/* Split a line in place on spaces and tabs. Returns the argument count. */
static int tokenize(char *text, char **argv, int max) {
    int count = 0;
    char *at = text;
    while (*at != '\0' && count < max) {
        while (*at == ' ' || *at == '\t') {
            at++;
        }
        if (*at == '\0') {
            break;
        }
        argv[count++] = at;
        while (*at != '\0' && *at != ' ' && *at != '\t') {
            at++;
        }
        if (*at != '\0') {
            *at++ = '\0';
        }
    }
    return count;
}

static int run_line(char *text) {
    char *argv[SHELL_ARGS_MAX];
    int argc = tokenize(text, argv, SHELL_ARGS_MAX);
    return execute(argc, argv);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    strlcpy(cwd, "/", sizeof(cwd));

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
        int status = run_line(buffer);
        return (status < 0) ? 1 : status;
    }
    if (argc == 2 && strcmp(argv[1], "-c") == 0) {
        print_line("shell: -c needs a command");
        return 2;
    }

    print_line("EchOS shell. Type help for the command list.");

    for (;;) {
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

        int status = run_line(line);
        if (status == -1 && strcmp(line, "exit") == 0) {
            print_line("bye");
            return 0;
        }
    }
}
