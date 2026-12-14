/*
 * EchOS — Terminal (Aurora edition).
 *
 * A working terminal, not a picture of one. It runs a built-in command
 * interpreter against the same kernel services the rest of user space uses:
 *
 *   ls, cd, pwd, cat, mkdir, rm, cp, mv   the VFS through opendir/read/write
 *   ps                                    SYS_GETINFO, one process at a time
 *   meminfo                               SYS_MEMINFO, real frame counters
 *   net                                   SYS_NETINFO, the live device
 *   uname                                 SYS_UNAME
 *   date                                  UTC date and time
 *   echo, help, clear, exit               the interpreter itself
 *
 * It does not spawn /BIN/SHELL.ELF: this window runs inside one process, and
 * a child's blocking reads would freeze the compositor's event loop for the
 * window. The command set is real, and `help` lists exactly what exists --
 * the terminal never accepts a command it cannot execute.
 */

#include <echos/gui.h>
#include <echos/netutil.h>
#include <echos/datetime.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/signal.h>
#include <echos/runtime.h>
#include <echos/string.h>

#define TERM_W     760
#define TERM_H     500
#define HEAD        46
#define FOOTER      28
#define LINE_H      16
#define MAX_LINES   24
#define LINE_MAX    96
#define INPUT_MAX   72
#define PATH_MAX_LEN 160
#define COPY_CHUNK  512

static struct gx_theme palette;
static const struct gx_theme *const theme = &palette;
static struct gx_prefs prefs;
static struct gx_window *window;

static char lines[MAX_LINES][LINE_MAX];
static int32_t line_count;
static char input[INPUT_MAX + 1];
static int32_t input_length;
#define HISTORY_SIZE 32
static char history[HISTORY_SIZE][INPUT_MAX + 1], draft[INPUT_MAX + 1];
static int history_count, history_pos;
static char cwd[PATH_MAX_LEN] = "/";
static char status[LINE_MAX];

static void copy_text(char *destination, uint32_t capacity,
                      const char *source) {
    uint32_t index = 0;
    while (index + 1 < capacity && source[index] != '\0') {
        destination[index] = source[index];
        index++;
    }
    destination[index] = '\0';
}

static int32_t text_length(const char *value) {
    int32_t count = 0;
    while (value[count] != '\0') {
        count++;
    }
    return count;
}

static void append(char *out, uint32_t capacity, const char *value) {
    uint32_t at = (uint32_t)text_length(out);
    for (uint32_t index = 0; value[index] != '\0' && at + 1 < capacity;
         index++) {
        out[at++] = value[index];
    }
    out[at] = '\0';
}

static void append_number(char *out, uint32_t capacity, uint64_t value) {
    char digits[24];
    int32_t at = 0;
    if (value == 0) {
        digits[at++] = '0';
    }
    while (value != 0 && at < 22) {
        digits[at++] = (char)('0' + value % 10);
        value /= 10;
    }
    uint32_t used = (uint32_t)text_length(out);
    while (at > 0 && used + 1 < capacity) {
        out[used++] = digits[--at];
    }
    out[used] = '\0';
}

static void screen_line(const char *value) {
    if (line_count == MAX_LINES) {
        for (int32_t index = 1; index < MAX_LINES; index++) {
            copy_text(lines[index - 1], LINE_MAX, lines[index]);
        }
        line_count--;
    }
    copy_text(lines[line_count++], LINE_MAX, value);
}

static void join_path(char *out, uint32_t capacity, const char *directory,
                      const char *name) {
    out[0] = '\0';
    if (name[0] == '/') {
        append(out, capacity, name);
        return;
    }
    append(out, capacity, directory);
    if (text_length(directory) > 1) {
        append(out, capacity, "/");
    }
    append(out, capacity, name);
}

static void simplify(char *path) {
    /* Collapse ".." and "." in an absolute path without allocating: one
     * pass over the segments, rewriting in place. */
    char result[PATH_MAX_LEN];
    int32_t at = 0;
    result[at++] = '/';
    result[at] = '\0';
    int32_t index = path[0] == '/' ? 1 : 0;
    while (path[index] != '\0' && at < PATH_MAX_LEN - 2) {
        while (path[index] == '/') {
            index++;
        }
        char segment[ECHOS_DIRENT_NAME_MAX];
        int32_t count = 0;
        while (path[index] != '\0' && path[index] != '/' && count < 62) {
            segment[count++] = path[index++];
        }
        segment[count] = '\0';
        if (count == 0) {
            continue;
        }
        if (segment[0] == '.' && segment[1] == '\0') {
            continue;
        }
        if (segment[0] == '.' && segment[1] == '.' && segment[2] == '\0') {
            while (at > 1 && result[at - 1] != '/') {
                at--;
            }
            if (at > 1) {
                at--;
            }
            result[at] = '\0';
            continue;
        }
        int32_t before = at;
        if (at > 1) {
            result[at++] = '/';
        }
        for (int32_t part = 0; part < count && at < PATH_MAX_LEN - 1; part++) {
            result[at++] = segment[part];
        }
        result[at] = '\0';
        (void)before;
    }
    if (at == 0) {
        result[at++] = '/';
        result[at] = '\0';
    }
    copy_text(path, PATH_MAX_LEN, result);
}

/* ---- commands ----------------------------------------------------------- */

static bool resolve(char *out, uint32_t capacity, const char *name) {
    if (name == NULL || name[0] == '\0') {
        copy_text(out, capacity, cwd);
        return true;
    }
    join_path(out, capacity, cwd, name);
    simplify(out);
    return true;
}

static void command_ls(const char *argument) {
    char path[PATH_MAX_LEN];
    resolve(path, sizeof(path), argument);
    int directory = opendir(path);
    if (directory < 0) {
        screen_line("ls: cannot open that path");
        return;
    }
    struct echos_dirent entry;
    int32_t count = 0;
    while (readdir(directory, &entry) == 1) {
        char line[LINE_MAX];
        line[0] = '\0';
        append(line, sizeof(line), entry.type == ECHOS_DIRENT_DIRECTORY ? "d "
                                                                        : "  ");
        append(line, sizeof(line), entry.name);
        if (entry.type != ECHOS_DIRENT_DIRECTORY) {
            uint32_t used = (uint32_t)text_length(line);
            while (used < 40) {
                line[used++] = ' ';
            }
            line[used] = '\0';
            append_number(line, sizeof(line), entry.size);
            append(line, sizeof(line), " bytes");
        }
        screen_line(line);
        count++;
        if (count >= 22) {
            screen_line("  ... (more entries)");
            break;
        }
    }
    close(directory);
    if (count == 0) {
        screen_line("(empty directory)");
    }
}

static void command_cd(const char *argument) {
    if (argument == NULL || argument[0] == '\0') {
        copy_text(cwd, sizeof(cwd), "/");
        return;
    }
    char target[PATH_MAX_LEN];
    resolve(target, sizeof(target), argument);
    int directory = opendir(target);
    if (directory < 0) {
        screen_line("cd: no such directory");
        return;
    }
    close(directory);
    copy_text(cwd, sizeof(cwd), target);
}

static void command_cat(const char *argument) {
    if (argument == NULL || argument[0] == '\0') {
        screen_line("usage: cat <file>");
        return;
    }
    char path[PATH_MAX_LEN];
    resolve(path, sizeof(path), argument);
    int file = open(path, O_RDONLY);
    if (file < 0) {
        screen_line("cat: cannot open that file");
        return;
    }
    char buffer[COPY_CHUNK + 1];
    int got;
    int32_t printed = 0;
    while ((got = (int)read(file, buffer, COPY_CHUNK)) > 0) {
        int32_t at = 0;
        while (at < got) {
            int32_t end = at;
            while (end < got && buffer[end] != '\n') {
                end++;
            }
            char line[LINE_MAX];
            int32_t count = 0;
            for (int32_t index = at; index < end && count < LINE_MAX - 1;
                 index++) {
                char ch = buffer[index];
                line[count++] = (ch >= 32 && ch < 127) ? ch : '.';
            }
            line[count] = '\0';
            screen_line(line);
            printed++;
            if (printed >= 22) {
                screen_line("  ... (output truncated in this window)");
                close(file);
                return;
            }
            at = end < got ? end + 1 : got;
        }
    }
    close(file);
}

static void command_mkdir(const char *argument) {
    if (argument == NULL || argument[0] == '\0') {
        screen_line("usage: mkdir <name>");
        return;
    }
    char path[PATH_MAX_LEN];
    resolve(path, sizeof(path), argument);
    if (mkdir(path) != 0) {
        screen_line("mkdir: the filesystem refused it");
        return;
    }
    char line[LINE_MAX];
    line[0] = '\0';
    append(line, sizeof(line), "created ");
    append(line, sizeof(line), path);
    screen_line(line);
}

static void command_rm(const char *argument) {
    if (argument == NULL || argument[0] == '\0') {
        screen_line("usage: rm <file>");
        return;
    }
    char path[PATH_MAX_LEN];
    resolve(path, sizeof(path), argument);
    struct echos_stat info;
    if (stat(path, &info) != 0) {
        screen_line("rm: no such file");
        return;
    }
    int result = info.type == ECHOS_STAT_DIRECTORY ? rmdir(path) : unlink(path);
    screen_line(result == 0 ? "removed" : "rm: the filesystem refused it");
}

static void command_cp(const char *from, const char *to) {
    if (from == NULL || to == NULL) {
        screen_line("usage: cp <source> <target>");
        return;
    }
    char source_path[PATH_MAX_LEN];
    char target_path[PATH_MAX_LEN];
    resolve(source_path, sizeof(source_path), from);
    resolve(target_path, sizeof(target_path), to);
    int source = open(source_path, O_RDONLY);
    if (source < 0) {
        screen_line("cp: cannot open the source");
        return;
    }
    int target = open(target_path, O_WRONLY | O_CREAT | O_TRUNC);
    if (target < 0) {
        close(source);
        screen_line("cp: cannot create the target");
        return;
    }
    char buffer[COPY_CHUNK];
    int got;
    bool ok = true;
    while ((got = (int)read(source, buffer, sizeof(buffer))) > 0) {
        int at = 0;
        while (at < got) {
            int written = (int)write(target, buffer + at,
                                     (size_t)(got - at));
            if (written <= 0) {
                ok = false;
                break;
            }
            at += written;
        }
        if (!ok) {
            break;
        }
    }
    close(source);
    close(target);
    screen_line(ok ? "copied" : "cp: the filesystem refused the write");
}

static void command_mv(const char *from, const char *to) {
    if (from == NULL || to == NULL) {
        screen_line("usage: mv <source> <target>");
        return;
    }
    char source_path[PATH_MAX_LEN];
    char target_path[PATH_MAX_LEN];
    resolve(source_path, sizeof(source_path), from);
    resolve(target_path, sizeof(target_path), to);
    screen_line(rename(source_path, target_path) == 0 ? "moved"
                                                    : "mv: refused");
}

static void command_ps(void) {
    struct echos_procinfo info;
    screen_line("  PID  PPID  STATE      TICKS  NAME");
    for (unsigned index = 0; index < 40; index++) {
        if (getinfo(index, &info) != 0) {
            break;
        }
        char line[LINE_MAX];
        line[0] = '\0';
        char number[16];
        number[0] = '\0';
        append_number(number, sizeof(number), info.pid);
        uint32_t used = (uint32_t)text_length(line);
        while (used + text_length(number) < 6) {
            line[used++] = ' ';
        }
        line[used] = '\0';
        append(line, sizeof(line), number);
        number[0] = '\0';
        append_number(number, sizeof(number), info.ppid);
        used = (uint32_t)text_length(line);
        while (used + text_length(number) < 13) {
            line[used++] = ' ';
        }
        line[used] = '\0';
        append(line, sizeof(line), number);
        append(line, sizeof(line), "  ");
        append(line, sizeof(line), process_state_name(info.state));
        used = (uint32_t)text_length(line);
        while (used < 32) {
            line[used++] = ' ';
        }
        line[used] = '\0';
        number[0] = '\0';
        append_number(number, sizeof(number), info.ticks);
        append(line, sizeof(line), number);
        used = (uint32_t)text_length(line);
        while (used < 40) {
            line[used++] = ' ';
        }
        line[used] = '\0';
        append(line, sizeof(line), info.name);
        screen_line(line);
    }
}

static void command_mem(void) {
    struct echos_meminfo info;
    if (meminfo(&info) != 0) {
        screen_line("meminfo: unavailable");
        return;
    }
    char line[LINE_MAX];
    line[0] = '\0';
    append(line, sizeof(line), "frames  ");
    append_number(line, sizeof(line), info.frames_total);
    append(line, sizeof(line), " total, ");
    append_number(line, sizeof(line), info.frames_free);
    append(line, sizeof(line), " free, ");
    append_number(line, sizeof(line), info.user_frames);
    append(line, sizeof(line), " in user space");
    screen_line(line);
    line[0] = '\0';
    append(line, sizeof(line), "heap    ");
    append_number(line, sizeof(line), info.heap_used / 1024);
    append(line, sizeof(line), " KB used, ");
    append_number(line, sizeof(line), info.heap_free / 1024);
    append(line, sizeof(line), " KB free");
    screen_line(line);
    line[0] = '\0';
    append(line, sizeof(line), "system  ");
    append_number(line, sizeof(line), info.processes);
    append(line, sizeof(line), " processes, ");
    append_number(line, sizeof(line), info.threads);
    append(line, sizeof(line), " threads since boot");
    screen_line(line);
}

static void command_net(void) {
    struct echos_netinfo info;
    if (netinfo(&info) != 0) {
        screen_line("net: no device");
        return;
    }
    char line[LINE_MAX];
    line[0] = '\0';
    append(line, sizeof(line), echos_nic_name(info.driver));
    append(line, sizeof(line), ", ");
    append(line, sizeof(line), info.link_up ? "link up, " : "link down, ");
    append(line, sizeof(line), info.configured ? "lease held" : "no lease");
    screen_line(line);
    if (info.ip != 0) {
        char address[16];
        echos_format_ip(info.ip, address);
        copy_text(line, sizeof(line), "ip ");
        append(line, sizeof(line), address);
        append(line, sizeof(line), "   gateway ");
        echos_format_ip(info.gateway, address);
        append(line, sizeof(line), address);
        append(line, sizeof(line), "   dns ");
        echos_format_ip(info.dns, address);
        append(line, sizeof(line), address);
        screen_line(line);
    }
    line[0] = '\0';
    append(line, sizeof(line), "traffic ");
    append_number(line, sizeof(line), info.rx_packets);
    append(line, sizeof(line), " received, ");
    append_number(line, sizeof(line), info.tx_packets);
    append(line, sizeof(line), " sent");
    screen_line(line);
}

static void command_uname(void) {
    struct echos_utsname name;
    if (uname(&name) != 0) {
        screen_line("uname: unavailable");
        return;
    }
    char line[LINE_MAX];
    line[0] = '\0';
    append(line, sizeof(line), name.sysname);
    append(line, sizeof(line), " ");
    append(line, sizeof(line), name.release);
    append(line, sizeof(line), " (");
    append(line, sizeof(line), name.version);
    append(line, sizeof(line), ") ");
    append(line, sizeof(line), name.machine);
    screen_line(line);
}

/* Only the private runtime image carries Firefox. Keep the command
 * asynchronous and display the executable's own stdout and stderr. */
static int firefox_pid, firefox_output = -1;
static char firefox_line[LINE_MAX];
static unsigned firefox_used;
static bool firefox_gui;

static void command_firefox(int argc, char **argv) {
    bool gui = argc == 2 && !strcmp(argv[1], "--window");
    if (argc > 2 || (argc == 2 && !gui && strcmp(argv[1], "--version"))) {
        screen_line("Usage  firefox --version");
        return;
    }
    if (firefox_pid) {
        screen_line("Firefox is already starting.");
        return;
    }
    if (gui) {
        int resources = open("/BIN/browser/omni.ja", O_RDONLY);
        if (resources < 0) {
            screen_line("Window testing requires make firefox-iso FIREFOX_GUI=1.");
            return;
        }
        close(resources);
    }
    int file = open("/BIN/FIREFOX.GNU", O_RDONLY);
    if (file < 0) {
        screen_line("Firefox requires the optional runtime image (make firefox-iso).");
        return;
    }
    close(file);
    int fds[2];
    if (pipe(fds) < 0) {
        screen_line("Could not open the Firefox output pipe.");
        return;
    }
    int pid = fork();
    if (!pid) {
        close(fds[0]);
        if (dup2(fds[1], 1) < 0 || dup2(fds[1], 2) < 0) exit(126);
        close(fds[1]);
        char *const args[] = {"/BIN/FIREFOX.GNU", gui ? "about:blank" : "--version", NULL};
        execv(args[0], args);
        exit(127);
    }
    close(fds[1]);
    if (pid < 0) {
        close(fds[0]);
        screen_line("Could not start Firefox.");
        return;
    }
    firefox_gui = gui;
    firefox_output = fds[0];
    firefox_pid = pid;
    firefox_used = 0;
    screen_line(gui ? "Testing Firefox window startup..." : "Loading Firefox to check its version...");
}

static void firefox_flush(void) {
    firefox_line[firefox_used] = 0;
    screen_line(firefox_line);
    printf("Terminal   : %s\n", firefox_line);
    firefox_used = 0;
}

static bool firefox_update(void) {
    if (!firefox_pid) return false;
    bool dirty = false;
    if (firefox_output >= 0) {
        if (!(poll(POLL_PIPE, firefox_output, 0) & POLL_PIPE)) return false;
        char buffer[256];
        int got = read(firefox_output, buffer, sizeof(buffer));
        if (got > 0) {
            for (int i = 0; i < got; i++) {
                char ch = buffer[i];
                if (ch != '\n') firefox_line[firefox_used++] = ch;
                if (ch == '\n' || firefox_used == sizeof(firefox_line) - 1) {
                    firefox_flush();
                    dirty = true;
                }
            }
            return dirty;
        }
        close(firefox_output);
        firefox_output = -1;
        if (firefox_used) {
            firefox_flush();
            dirty = true;
        }
    }
    uint64_t result;
    int done = waitpid_flags(firefox_pid, &result, ECHOS_WNOHANG);
    if (!done) return dirty;
    if (done < 0 || !ECHOS_WEXITED(result) || ECHOS_WEXITSTATUS(result))
        screen_line(firefox_gui ? "Firefox window startup failed. See the serial log." :
                    "Firefox startup failed. Check the runtime image and VM memory.");
    else
        printf("Terminal   : Firefox %s\n", firefox_gui ? "window process exited" : "version check passed");
    firefox_pid = 0;
    return true;
}

static void command_linux(void) {
    int pid = fork();
    if (!pid) {
        char *const args[] = {"/BIN/LINUX.PIE", NULL};
        execv(args[0], args);
        exit(127);
    }
    uint64_t status = 0;
    if (pid < 0 || waitpid(pid, &status) != pid || !ECHOS_WEXITED(status)) {
        screen_line("Linux demo could not run.");
    } else if (ECHOS_WEXITSTATUS(status) == 0) {
        screen_line("Linux PIE passed. Shared function, file reads and private mapping verified.");
        printf("Terminal   : Linux PIE passed\n");
    } else {
        screen_line("Linux demo failed. Check LINUX.PIE, LD.SO and MANDEL.SO.");
    }
}

static void command_help(void) {
    screen_line("EchOS terminal commands");
    screen_line("  firefox --version   check the optional Firefox runtime");
    screen_line("  linux          run the Linux dynamic linker demo");
    screen_line("  ls [path]      list a directory through the VFS");
    screen_line("  cd [path]      change directory      pwd   print it");
    screen_line("  cat <file>     read a text file      echo <text>");
    screen_line("  mkdir <name>   create a directory    rm <name>");
    screen_line("  cp <a> <b>     copy through the VFS  mv <a> <b>");
    screen_line("  ps             live processes        meminfo");
    screen_line("  net            network device        uname");
    screen_line("  date           UTC date and time     clear   exit");
}

static void run_command(const char *line) {
    /* Echo the prompt and the command, like a shell. */
    char echo[LINE_MAX];
    echo[0] = '\0';
    append(echo, sizeof(echo), "echos:");
    append(echo, sizeof(echo), cwd);
    append(echo, sizeof(echo), "$ ");
    append(echo, sizeof(echo), line);
    screen_line(echo);
    printf("Terminal   : command '%s' in %s\n", line, cwd);

    char copy[INPUT_MAX + 1];
    copy_text(copy, sizeof(copy), line);
    char *argv[4];
    int32_t argc = 0;
    int32_t at = 0;
    while (copy[at] != '\0' && argc < 4) {
        while (copy[at] == ' ') {
            at++;
        }
        if (copy[at] == '\0') {
            break;
        }
        argv[argc++] = &copy[at];
        while (copy[at] != '\0' && copy[at] != ' ') {
            at++;
        }
        if (copy[at] != '\0') {
            copy[at++] = '\0';
        }
    }
    if (argc == 0) {
        return;
    }
    const char *command = argv[0];
    if (!strcmp(command, "linux")) {
        command_linux();
    } else if (!strcmp(command, "firefox")) {
        command_firefox(argc, argv);
    } else if (!strcmp(command, "ls")) {
        command_ls(argc > 1 ? argv[1] : NULL);
    } else if (!strcmp(command, "cd")) {
        command_cd(argc > 1 ? argv[1] : NULL);
    } else if (!strcmp(command, "pwd")) {
        screen_line(cwd);
    } else if (!strcmp(command, "cat")) {
        command_cat(argc > 1 ? argv[1] : NULL);
    } else if (!strcmp(command, "echo")) {
        char text[LINE_MAX];
        text[0] = '\0';
        for (int32_t index = 1; index < argc; index++) {
            if (index > 1) {
                append(text, sizeof(text), " ");
            }
            append(text, sizeof(text), argv[index]);
        }
        screen_line(text);
    } else if (!strcmp(command, "mkdir")) {
        command_mkdir(argc > 1 ? argv[1] : NULL);
    } else if (!strcmp(command, "rm")) {
        command_rm(argc > 1 ? argv[1] : NULL);
    } else if (!strcmp(command, "cp")) {
        command_cp(argc > 1 ? argv[1] : NULL, argc > 2 ? argv[2] : NULL);
    } else if (!strcmp(command, "mv")) {
        command_mv(argc > 1 ? argv[1] : NULL, argc > 2 ? argv[2] : NULL);
    } else if (!strcmp(command, "ps")) {
        command_ps();
    } else if (!strcmp(command, "meminfo") || !strcmp(command, "mem")) {
        command_mem();
    } else if (!strcmp(command, "net")) {
        command_net();
    } else if (!strcmp(command, "uname")) {
        command_uname();
    } else if (!strcmp(command, "date")) {
        char text[24];
        screen_line(format_utc(text, rtc_utc()) ? text : "RTC unavailable");
    } else if (!strcmp(command, "clear")) {
        line_count = 0;
    } else if (!strcmp(command, "help")) {
        command_help();
    } else if (!strcmp(command, "exit")) {
        exit(0);
    } else {
        char text[LINE_MAX];
        text[0] = '\0';
        append(text, sizeof(text), "not a command: ");
        append(text, sizeof(text), command);
        append(text, sizeof(text), "  (type help)");
        screen_line(text);
    }
}

/* ---- drawing ------------------------------------------------------------ */

/* Editing the command line changes only this strip of the shared surface. */
static void draw_prompt(bool present) {
    struct gfx_surface *surface = &window->surface;
    int32_t width = window->width;
    int32_t prompt_y = window->height - FOOTER - 30;
    struct gfx_rect strip = {0, prompt_y, width, 30};
    gfx_fill_rect(surface, strip, theme->back);
    char prompt[PATH_MAX_LEN + 16];
    prompt[0] = '\0';
    append(prompt, sizeof(prompt), "echos:");
    append(prompt, sizeof(prompt), cwd);
    append(prompt, sizeof(prompt), "$");
    /* Retain the end of deep paths, leaving room for the caret. */
    int32_t cells = (width - 32 - 12) / 8 - input_length;
    int32_t skip = text_length(prompt) - cells;
    const char *visible_prompt = prompt + (skip > 0 ? skip : 0);
    gx_mono(surface, 16, prompt_y + 8, visible_prompt, theme->accent_bright);
    int32_t prompt_width = gfx_text_width(visible_prompt, 1) + 10;
    gx_mono(surface, 16 + prompt_width, prompt_y + 8, input, theme->text);
    gfx_fill_rect(surface,
                  (struct gfx_rect){16 + prompt_width +
                                        input_length * 8 + 1,
                                    prompt_y + 6, 1, 12},
                  theme->accent);

    if (present) gx_present_rect(window, strip);
}

static void redraw(void) {
    struct gfx_surface *surface = &window->surface;
    int32_t width = window->width;
    int32_t height = window->height;
    gfx_fill(surface, theme->back);

    gfx_fill_rect(surface, (struct gfx_rect){0, 0, width, HEAD},
                  theme->header);
    gfx_fill_rect(surface, (struct gfx_rect){0, HEAD - 1, width, 1},
                  theme->border);
    gx_icon(surface, 18, 12, 22, GX_ICON_TERMINAL, theme->accent_bright);
    gx_bold(surface, 48, 9, "Terminal", theme->text);
    gx_text_fit(surface, 48, 27, width - 160, cwd, 1, theme->dim);
    gx_text(surface, width - 96, 19, "EchOS", 1, theme->dim);

    gfx_set_clip(surface, (struct gfx_rect){16, HEAD, width - 32, height - HEAD - FOOTER});
    int32_t y = HEAD + 10;
    for (int32_t index = 0; index < line_count; index++) {
        uint32_t colour = theme->text;
        if (lines[index][0] == 'e' && lines[index][1] == 'c' &&
            lines[index][2] == 'h') {
            colour = theme->accent_bright;
        } else if (text_length(lines[index]) > 0 &&
                   lines[index][0] == 'n' && lines[index][1] == 'o' &&
                   lines[index][2] == 't') {
            colour = theme->warn;
        }
        gx_mono(surface, 16, y, lines[index], colour);
        y += LINE_H;
    }

    gfx_clear_clip(surface);
    int32_t prompt_y = height - FOOTER - 30;
    gfx_fill_rect(surface,
                  (struct gfx_rect){0, prompt_y - 6, width, 1},
                  theme->border);
    draw_prompt(false);
    gfx_fill_rect(surface,
                  (struct gfx_rect){0, height - FOOTER, width, FOOTER},
                  theme->header);
    gfx_fill_rect(surface, (struct gfx_rect){0, height - FOOTER, width, 1},
                  theme->border);
    gx_text_fit(surface, 16, height - 19, width - 240, status, 1, theme->dim);
    const char *hint = "Up / Down   History";
    gx_text(surface, width - gx_text_width(hint, 1) - 16, height - 19, hint, 1, theme->dim);

    gx_present(window);
}

/* ---- input -------------------------------------------------------------- */

static void remember(void) {
    if (!history_count || strcmp(input, history[history_count - 1])) {
        if (history_count == HISTORY_SIZE) {
            memmove(history, history + 1, sizeof(history) - sizeof(history[0]));
            history_count--;
        }
        copy_text(history[history_count++], sizeof(history[0]), input);
    }
    history_pos = history_count;
}

static void handle_event(const struct gx_event *event) {
    if (event->type != ECHOS_GFX_EV_KEY || !event->pressed) {
        return;
    }
    if (event->key == 0x48 || event->key == 0x50) {
        int next = history_pos + (event->key == 0x48 ? -1 : 1);
        if (next < 0 || next > history_count) return;
        if (history_pos == history_count) copy_text(draft, sizeof(draft), input);
        history_pos = next;
        copy_text(input, sizeof(input), next == history_count ? draft : history[next]);
        input_length = (int32_t)strlen(input);
        return;
    }
    if (event->key == 0x1C) {
        input[input_length] = '\0';
        if (input_length > 0) {
            remember();
            run_command(input);
        }
        history_pos = history_count;
        input_length = 0;
        input[0] = '\0';
        return;
    }
    if (event->key == 0x0E) {
        if (input_length > 0) {
            input_length--;
            input[input_length] = '\0';
        }
        return;
    }
    char ch = (char)event->character;
    if (ch >= 32 && ch < 127 && input_length < INPUT_MAX) {
        input[input_length++] = ch;
        input[input_length] = '\0';
    }
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    if (gx_connect() != 0) {
        printf("Terminal   : no graphics server (%d)\n", errno);
        return 1;
    }
    (void)gx_prefs_load(&prefs);
    palette = gx_theme_for(&prefs);
    window = gx_open("Terminal", TERM_W, TERM_H);
    if (window == NULL) {
        printf("Terminal   : could not create its window (%d)\n", errno);
        return 1;
    }
    copy_text(status, sizeof(status), "built-in command interpreter");
    screen_line("EchOS Terminal");
    screen_line("Type help for the command list.");
    printf("Terminal   : window %ux%u, built-in VFS interpreter\n", TERM_W,
           TERM_H);
    redraw();
    for (;;) {
        bool dirty = false, full = false;
        struct gx_event event;
        while (gx_poll(window, &event) > 0) {
            if (event.type == ECHOS_GFX_EV_CLOSE) {
                gx_close(window);
                return 0;
            }
            if (event.type == ECHOS_GFX_EV_KEY && event.pressed) {
                dirty = true;
                if (event.key == 0x1C) full = true;
            }
            handle_event(&event);
        }
        if (firefox_update()) full = true;
        if (full) redraw();
        else if (dirty) draw_prompt(true);
        if (firefox_output >= 0)
            (void)poll(POLL_WINDOW | POLL_PIPE, firefox_output, ECHOS_TIMER_HZ);
        else
            (void)poll(POLL_WINDOW, -1, firefox_pid ? 1 : ECHOS_TIMER_HZ * 5);
    }
}
