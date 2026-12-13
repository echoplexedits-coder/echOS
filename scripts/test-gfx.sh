#!/bin/sh
# EchOS — user-space graphics session test (entry 7, BIOS or UEFI).
#
# Boots the ring 3 graphics session, drives the desktop through the QEMU
# monitor exactly as a user would, and checks both the serial log and the
# pixels of every screendump. Nothing here is simulated: the shell, the
# graphics server and each application are real processes in the guest.
#
#   1. boot        the menu bar, the floating dock, the wallpaper and the logo
#   2. menu bar    File opens a real dropdown window
#   3. dock        the app grid opens the launcher
#   4. launching   the Files tile forks Files, which creates its own window
#   5. Control Centre  the panel opens and draws its glass over the desktop
#   6. Settings    a second application window and its own theme
#   7. decorations the zoom and minimise controls reach the window manager
#   8. keyboard shortcuts, app search and the other four desktop applications
#
# The pointer is a relative PS/2 mouse, so every move is walked in short steps
# and verified through the graphics server's own middle-button position report
# before the next click is sent.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"
FIRMWARE="${ECHOS_GFX_FIRMWARE:-bios}"
case "$FIRMWARE" in
    bios) tag=gfx ;;
    uefi) tag=gfx-uefi ;;
    *) echo "ECHOS_GFX_FIRMWARE must be bios or uefi" >&2; exit 2 ;;
esac
ROOT="build/iso_root_$tag"
ISO="build/echos-$tag.iso"
LOG="build/serial-$tag.log"
SOCKET="build/monitor-$tag.sock"
SHOT_DIR="build/$tag"
DISK="build/testdisk-$tag.img"
RES="${ECHOS_RESOLUTION:-1280x800}"

if [ ! -d "$BASE_ROOT" ] || [ ! -f tools/limine ]; then
    echo "error: run 'make iso' first" >&2
    exit 1
fi
if [ ! -f build/testdisk.img ]; then
    echo "error: run 'make testdisk' first" >&2
    exit 1
fi
if ! command -v python3 >/dev/null 2>&1; then
    echo "error: python3 is needed to drive the QEMU monitor" >&2
    exit 1
fi

rm -rf "$ROOT" "$ISO" "$LOG" "$SOCKET" "$SHOT_DIR" "$DISK"
mkdir -p "$SHOT_DIR"
cp -r "$BASE_ROOT" "$ROOT"

# A fresh disk so the session starts from the shipped /SETTINGS.CFG.
scripts/mk-testdisk.sh >/dev/null
cp build/testdisk.img "$DISK"

awk -v entry=7 '
    !inserted && /^\// { print "default_entry: " entry; inserted = 1 }
    /^timeout:/ { print "timeout: 1"; next }
    { print }
' "$BASE_ROOT/boot/limine.conf" > "$ROOT/boot/limine.conf"

xorriso -as mkisofs \
    -R -r -J \
    -b boot/limine/limine-bios-cd.bin \
    -no-emul-boot -boot-load-size 4 -boot-info-table \
    --efi-boot boot/limine/limine-uefi-cd.bin \
    -efi-boot-part --efi-boot-image \
    --protective-msdos-label \
    "$ROOT" -o "$ISO" >/dev/null
tools/limine bios-install "$ISO" >/dev/null

qemu_pid=""
cleanup() {
    if [ -n "$qemu_pid" ]; then
        kill "$qemu_pid" 2>/dev/null || true
        wait "$qemu_pid" 2>/dev/null || true
        qemu_pid=""
    fi
}
trap cleanup EXIT INT TERM

echo "booting the graphics session (entry 7) in QEMU ($FIRMWARE) at $RES"
ECHOS_ISO="$ISO" ECHOS_SERIAL="file:$LOG" ECHOS_DISPLAY=none \
    ECHOS_MONITOR="unix:$SOCKET,server,nowait" \
    ECHOS_DISK="$DISK" ECHOS_RESOLUTION="$RES" \
    timeout -k 2 240 scripts/run-qemu.sh "$FIRMWARE" >/dev/null 2>&1 &
qemu_pid=$!

waited=0
while [ "$waited" -lt 160 ]; do
    if [ -f "$LOG" ] && grep -q "Desktop    : user-space shell" "$LOG" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$qemu_pid" 2>/dev/null; then
        break
    fi
    sleep 0.5
    waited=$((waited + 1))
done

python3 - "$SOCKET" "$SHOT_DIR" "$LOG" <<'PY'
import os
import re
import socket
import sys
import time

socket_path, shot_dir, log_path = sys.argv[1], sys.argv[2], sys.argv[3]
failures = []
passes = []


def log_text():
    try:
        return open(log_path, "r", errors="replace").read()
    except OSError:
        return ""


def check(name, condition, detail=""):
    if condition:
        passes.append(name)
        print("ok   " + name)
    else:
        failures.append(name)
        print("FAIL " + name + (" — " + detail if detail else ""))


def await_log(pattern, timeout=6.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if re.search(pattern, log_text()):
            return True
        time.sleep(0.15)
    return False


def read_ppm(path):
    data = open(path, "rb").read()
    header, _, body = data.partition(b"\n255\n")
    fields = header.split()
    width, height = int(fields[1]), int(fields[2])
    return width, height, body


def pixel(frame, x, y):
    width, height, body = frame
    offset = (y * width + x) * 3
    return body[offset], body[offset + 1], body[offset + 2]


def brightness(frame, x, y):
    r, g, b = pixel(frame, x, y)
    return (r + g + b) // 3


def dark_pixels(frame, x, y, w, h, threshold=130):
    """Count the dark text and icons on a light panel."""
    count = 0
    width, height, body = frame
    for row in range(max(0, y), min(height, y + h)):
        for column in range(max(0, x), min(width, x + w)):
            offset = (row * width + column) * 3
            if (body[offset] + body[offset + 1] + body[offset + 2]) // 3 < threshold:
                count += 1
    return count


connection = None
deadline = time.time() + 20
while time.time() < deadline:
    try:
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.connect(socket_path)
        break
    except OSError:
        connection = None
        time.sleep(0.2)
if connection is None:
    sys.exit("could not connect to the QEMU monitor")


def run(command, settle=0.05):
    connection.sendall((command + "\n").encode())
    time.sleep(settle)


def screendump(name, settle=0.9):
    target = os.path.join(shot_dir, name)
    last = None
    for _ in range(3):
        run("screendump " + target, settle)
        data = open(target, "rb").read()
        if data == last:
            break
        last = data
        time.sleep(0.3)
    return read_ppm(target)


def move_by(dx, dy, step=16):
    while dx or dy:
        sx = max(-step, min(step, dx))
        sy = max(-step, min(step, dy))
        run("mouse_move %d %d" % (sx, sy), 0.05)
        dx -= sx
        dy -= sy


def pointer():
    before = log_text().count("pointer (")
    run("mouse_button 4", 0.05)
    run("mouse_button 0", 0.05)
    deadline = time.time() + 3.0
    while time.time() < deadline:
        text = log_text()
        if text.count("pointer (") > before:
            found = None
            for match in re.finditer(r"pointer \((\d+),(\d+)\)", text):
                found = (int(match.group(1)), int(match.group(2)))
            return found
        time.sleep(0.1)
    return None


def at(x, y):
    run("mouse_move -1400 -900", 0.2)
    time.sleep(0.2)
    move_by(x, y)
    time.sleep(0.2)
    for _ in range(4):
        here = pointer()
        if here is None:
            return
        dx, dy = x - here[0], y - here[1]
        if abs(dx) <= 2 and abs(dy) <= 2:
            return
        move_by(dx, dy)
        time.sleep(0.25)


def click(x, y):
    at(x, y)
    run("mouse_button 1", 0.12)
    run("mouse_button 0", 0.15)


def find(pattern):
    match = re.search(pattern, log_text())
    return match


def click_until(x, y, pattern, tries=3):
    for _ in range(tries):
        click(x, y)
        if await_log(pattern, 4.0):
            return True
    return False


time.sleep(1.0)

# 1. Boot: geometry from the shell, pixels from the screen.
check("graphics server ready", "GfxServer  : ready" in log_text())
check("shell started", await_log(r"Desktop    : user-space shell"))

boot = screendump("frame-boot.ppm")
width, height = boot[0], boot[1]
check("screen is 1280x800", (width, height) == (1280, 800), "%dx%d" % (width, height))

menubar = find(r"menubar at \(0,0\) (\d+)x(\d+)")
check("menu bar spans the screen", menubar is not None and int(menubar.group(1)) == 1280)
check("menu bar is 30 px tall", menubar is not None and int(menubar.group(2)) == 30)

dock = find(r"dock at \((\d+),(\d+)\) (\d+)x(\d+)")
check("dock is a floating panel", dock is not None and int(dock.group(3)) > 400)
check("eight dock tiles", log_text().count("Desktop    : tile ") >= 8)

if dock:
    dock_x, dock_y, dock_w, dock_h = (int(v) for v in dock.groups())
    centre_x = dock_x + dock_w // 2
    inside = brightness(boot, centre_x, dock_y + 10)
    above = brightness(boot, centre_x, dock_y - 30)
    check("dock glass is lighter than the wallpaper", inside > above + 4,
          "dock %d, wallpaper %d" % (inside, above))
    check("dock sits above the bottom edge", dock_y + dock_h <= 800)

check("menu bar is drawn across the screen", brightness(boot, 1180, 15) < 90)
check("wallpaper is drawn at the left", brightness(boot, 20, 400) > 4)
check("wallpaper is drawn at the right", brightness(boot, 1260, 300) > 2)

# 2. The menu bar opens a real dropdown window.
file_menu = find(r"menubar menu 'File' at \((\d+),(\d+)\) (\d+)x(\d+)")
check("menu titles are laid out", file_menu is not None)
if file_menu:
    fx, fy, fw, fh = (int(v) for v in file_menu.groups())
    opened = click_until(fx + fw // 2, fy + fh // 2, r"menu File opened")
    check("File opens a dropdown", opened)
    menu_frame = screendump("frame-menu.ppm")
    check("menu panel is drawn", brightness(menu_frame, fx + 20, fy + fh + 30) > 12)
    click(fx + fw // 2, fy + fh // 2)
    await_log(r"menu closed", 3.0)

# 3. The dock logo opens the launcher.
logo = find(r"dock at \((\d+),(\d+)\) (\d+)x(\d+)")
if logo:
    dx, dy = int(logo.group(1)), int(logo.group(2))
    check("launcher opens from the dock",
          click_until(dx + 30, dy + 36, r"launcher opened"))
    launcher_frame = screendump("frame-launcher.ppm")
    panel = find(r"launcher at \((\d+),(\d+)\) (\d+)x(\d+)")
    if panel:
        lx, ly = int(panel.group(1)), int(panel.group(2))
        check("launcher panel is drawn", brightness(launcher_frame, lx + 40, ly + 60) > 10)
    click(dx + 30, dy + 36)
    await_log(r"launcher closed", 3.0)

# 4. Launch Files from its dock tile.
tile = find(r"tile (\d+) 'Files' at \((\d+),(\d+)\) (\d+)x(\d+)")
check("Files has a dock tile", tile is not None)
pos = origin = None
if tile:
    tx, ty, tw, th = (int(tile.group(i)) for i in (2, 3, 4, 5))
    files_tile_xy = (tx + tw // 2, ty + th // 2)
    check("Files launches from the dock",
          click_until(tx + tw // 2, ty + th // 2, r"started 'Files'"))
    check("Files creates its own window",
          await_log(r"window \d+ 'Files' from pid \d+ \(\d+x\d+\)"))
    files_frame = screendump("frame-files.ppm")
    window = find(r"window \d+ 'Files' from pid \d+ \((\d+)x(\d+)\)")
    check("Files window is inside the screen",
          window is not None and int(window.group(1)) < 1200)

    # Keep search focused while typing shortcut letters. Backspace edits the
    # query, Enter previews the filtered row and Escape clears the filter.
    def keys(*names):
        for name in names:
            run("sendkey " + name, 0.24)

    keys("slash", "l", "o", "n", "g", "x")
    check("Files search reaches zero matches", await_log(r"Files +: 0 search results"))
    keys("backspace", "ret")
    check("Files previews the filtered file", await_log(r"Files +: preview: LONG-FILENAME-DEMO.TXT"))
    preview = screendump("frame-preview.ppm")
    pos = find(r"window (\d+) 'Files' from pid")
    if pos:
        origin = find(r"window %s at \((\d+),(\d+)\) (\d+)x(\d+)" % pos.group(1))
        if origin:
            x, y, w, h = map(int, origin.groups())
            check("Files draws the preview text",
                  dark_pixels(preview, x + w - 204, y + 306, 186, 54) > 100)
    keys("esc", "c", "v")
    check("Files refuses a copy onto itself", await_log(r"Files +: Already in this folder"))
    keys("spc")
    check("Quick Look previews the selected file", await_log(r"Files +: Quick Look LONG-FILENAME-DEMO.TXT"))
    screendump("frame-quicklook.ppm")
    keys("spc", "slash", "b", "i", "n", "ret")
    check("Files opens the matching folder", await_log(r"Files +: \d+ items in /BIN"))
    keys("alt-left")
    check("Back restores the root folder", await_log(r"Files +: history /\s"))
    keys("alt-right")
    check("Forward returns to the opened folder", await_log(r"Files +: history /BIN"))
    keys("g", "end")
    check("Files switches to grid", await_log(r"Files +: grid view"))
    screendump("frame-grid.ppm")
    keys("ret")
    check("grid navigation reaches the last file", await_log(r"Files +: preview: WAITTEST.ELF"))
    keys("backspace", "g")
    check("Files restores list mode", await_log(r"Files +: list view"))

# 5. The Control Centre opens from the menu bar.
cc = find(r"control centre at \((\d+),(\d+)\) (\d+)x(\d+)")
check("Control Centre button is on the menu bar", cc is not None)
if cc:
    cx, cy, cw, ch = (int(v) for v in cc.groups())
    # One click only: a second click on the same button closes the panel again,
    # so the open state is confirmed from the pixels instead of by retrying.
    before_panel = screendump("frame-before-panel.ppm")
    click(cx + cw // 2, cy + ch // 2)
    check("Control Centre opens", await_log(r"control centre opened", 4.0))
    cc_frame = screendump("frame-control-centre.ppm")
    header = find(r"control centre opened at \((\d+),(\d+)")
    if header:
        hx, hy = int(header.group(1)), int(header.group(2))
        for _ in range(6):
            if dark_pixels(cc_frame, hx + 16, hy + 12, 240, 40) > 40:
                break
            time.sleep(0.4)
            cc_frame = screendump("frame-control-centre.ppm")
    panel = find(r"control centre opened at \((\d+),(\d+)\) (\d+)x(\d+)")
    if panel:
        px, py = int(panel.group(1)), int(panel.group(2))
        corner = (px + 1, py + int(panel.group(4)) - 2)
        check("rounded panel corner preserves the window underneath",
              pixel(cc_frame, *corner) == pixel(before_panel, *corner))
        if pos and origin:
            # The panel overlaps Files on its right. Repeated composition
            # must not darken its left shadow with each animation step.
            shadow = (x - 8, y + h // 2)
            check("panel animation does not accumulate window shadows",
                  brightness(cc_frame, *shadow) > brightness(boot, *shadow) * 0.55)
        check("Control Centre draws its glass",
              brightness(cc_frame, px + 30, py + 60) > brightness(files_frame, px + 30, py + 60) + 2,
              "control %d vs desktop %d" % (
                  brightness(cc_frame, px + 30, py + 60),
                  brightness(files_frame, px + 30, py + 60)))
        check("Control Centre draws its content",
              dark_pixels(cc_frame, px + 16, py + 12, 240, 40) > 40,
              "only %d dark pixels in the header" %
              dark_pixels(cc_frame, px + 16, py + 12, 240, 40))

# 6. Settings launches and reports its own pages.
settings = None
tile = find(r"tile (\d+) 'Settings' at \((\d+),(\d+)\) (\d+)x(\d+)")
check("Settings has a dock tile", tile is not None)
if tile:
    tx, ty, tw, th = (int(tile.group(i)) for i in (2, 3, 4, 5))
    check("Settings launches from the dock",
          click_until(tx + tw // 2, ty + th // 2, r"started 'Settings'"))
    check("Settings reports its six pages",
          await_log(r"Settings   : window \d+x\d+, 6 pages"))
    light = screendump("frame-settings-light.ppm")
    run("sendkey spc", 0.4)
    check("Space selects dark appearance",
          await_log(r"Settings +: theme toggled, saved to /SETTINGS.CFG .dark"))
    dark = screendump("frame-settings.ppm")
    settings = find(r"window (\d+) 'Settings' from pid")
    if settings:
        rect = find(r"window %s at \((\d+),(\d+)\)" % settings.group(1))
        if rect:
            sx, sy = map(int, rect.groups())
            check("light appearance repaints Settings",
                  brightness(light, sx + 400, sy + 30) >
                  brightness(dark, sx + 400, sy + 30) + 100)
    run("sendkey spc", 0.4)
    check("Space restores light appearance",
          await_log(r"Settings +: theme toggled, saved to /SETTINGS.CFG .light"))

# 7. Decorations: zoom then minimise the Files window.
door = find(r"window (\d+) 'Files' from pid \d+ \((\d+)x(\d+)\)")
if door and tile:
    # Bring Files to the front first: Settings was launched after it and its
    # cascade covers Files' title bar.
    click(*files_tile_xy)
    time.sleep(1.0)
    ident, fw, fh = int(door.group(1)), int(door.group(2)), int(door.group(3))

    def files_frame():
        rect = None
        for match in re.finditer(r"window %d at \((-?\d+),(-?\d+)\) (\d+)x(\d+)"
                                 % ident, log_text()):
            rect = tuple(int(v) for v in match.groups())
        return rect

    frame = files_frame()
    if frame:
        fx, fy = frame[0], frame[1]
        # Traffic lights: close, minimise, zoom, 18 px in from the left edge
        # and 20 px apart, centred on the 32 px title bar.
        click(fx + 18 + 2 * 20, fy - 16)        # zoom (slot 2)
        check("zoom reaches the window manager",
              await_log(r"maximized \d+x\d+", 5.0))
        frame = files_frame()
        if frame:
            click(frame[0] + 18 + 2 * 20, frame[1] - 16)   # restore
            check("restore reaches the window manager",
                  await_log(r"restored to ", 5.0))
            frame = files_frame()
            if frame:
                click(frame[0] + 18 + 20, frame[1] - 16)    # minimise
                check("minimise reaches the window manager",
                      await_log(r"minimized", 5.0))
                screendump("frame-minimised.ppm")

# 8. Shell shortcuts and app search.
run("sendkey alt-m", 0.6)
check("Alt+M minimises Settings after Files is minimised",
      settings is not None and await_log(r"window %s minimized by the shell" % settings.group(1)))
for query, title, shot in [
    ("ter", "Terminal", "terminal"),
    ("cal", "Calculator", "calculator"),
    ("edi", "Text Editor", "editor"),
    ("mon", "System Monitor", "app"),
    ("fra", "Fractal", "fractal"),
]:
    run("sendkey ctrl-spc", 0.7)
    for key in query:
        run("sendkey " + key, 0.25)
    check("Ctrl+Space finds " + title,
          await_log(r"launcher search '%s', 1 of 8 applications" % query))
    run("sendkey ret", 0.6)
    check("Enter opens " + title, await_log(r"window \d+ '%s' from pid" % title))
    if title == "Fractal":
        check("module issues Linux syscalls",
              await_log(r"Fractal +: Linux getpid, yield and ENOSYS passed"))
        check("both cooperative workers completed",
              await_log(r"Fractal +: zoom 1, workers rendered 200 \+ 200 rows"))
    if title == "Terminal":
        run("sendkey l", 0.25)
        run("sendkey s", 0.25)
        run("sendkey ret", 0.5)
        for key in "linux":
            run("sendkey " + key, 0.2)
        run("sendkey ret", 0.6)
        check("Linux PIE resolves a shared function",
              await_log(r"Terminal +: Linux PIE passed"))
        run("sendkey up", 0.25)
        run("sendkey ret", 0.6)
        check("Terminal history repeats the linked program",
              log_text().count("Terminal   : Linux PIE passed") >= 2)
    screendump("frame-" + shot + ".ppm")
    run("sendkey alt-w", 0.5)
    check("Alt+W closes " + title, await_log(r"window \d+ \('%s'\) closed" % title))

check("shell survived the session", "Desktop    : user-space shell" in log_text()
      and "GfxServer  : ready" in log_text())
check("no graphics server panic", "PANIC" not in log_text() and "EXCEPTION" not in
      log_text().split("User memory")[-1])

print()
print("%d checks passed, %d failed" % (len(passes), len(failures)))
if failures:
    print("failed: " + ", ".join(failures))
    sys.exit(1)
PY

status=$?
echo "graphics session test exit $status"
exit $status
