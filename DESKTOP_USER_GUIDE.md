# EchOS desktop

Choose **EchOS v0.1 (graphics session)**, entry 7 in Limine, for the
user-space desktop. Entry 6 starts the earlier kernel desktop.

![EchOS launcher over the Pacific wallpaper](documentation/screenshots/gfx-launcher.png)

## Standalone live ISO

Run `make live-iso` to build `build/echOS-Live.iso`. Boot it as an optical
disc in an x86-64 VM with 512 MiB or more of memory and standard VGA.
The single boot entry starts the desktop under BIOS or UEFI. The bundled
FAT32 filesystem runs in RAM. Files and preferences reset on reboot.
The live session skips AHCI disk discovery.

```sh
ECHOS_ISO=build/echOS-Live.iso ECHOS_DISK=none scripts/run-qemu.sh bios
```

## Start a session with a separate disk

From the project root with the [build tools](README.md) installed, run
`make iso testdisk` and then `make run` on a machine with a display.
If the tools are installed inside the checkout, first run
`export ECHOS_TOOLS="$PWD/.echos-tools"`.

The ISO contains the kernel. The applications and files live on the attached
FAT32 image. **Rebuilding the test disk replaces its contents**, including
settings and documents. To keep your work, copy the fresh image to a separate
file once and use `ECHOS_DISK=/path/to/your-copy.img make run` for later sessions.

For a headless check, run `make test-gfx` for BIOS or
`ECHOS_GFX_FIRMWARE=uefi make test-gfx` for UEFI. Both rebuild the test
disk. QEMU captures the frames in `build/gfx/` or `build/gfx-uefi/` respectively.

After a BIOS graphics test, you can use the generated ISO to start directly
in the desktop on a machine with a display. This command uses the existing
`build/testdisk.img` by default.

```sh
ECHOS_ISO=build/echos-gfx.iso scripts/run-qemu.sh bios
```

## Open applications

- Press **Ctrl+Space**, click the magnifying glass in the menu bar, or click
  the grid on the left of the Dock. Type part of an application name, use
  the arrow keys to select it and press Enter. Escape dismisses the launcher.
- Click an application icon to launch it or return to its window. A dot below
  the icon indicates a running application. Right-clicking a running Dock
  icon force-quits the application and can discard unsaved work.
- Drag a title bar to move the window. The three buttons on its left close,
  minimise and zoom the window. Click the green button again to restore it.
  **Alt+M** minimises the active window. **Alt+W** requests that it close.
- New sessions start in Light mode unless you saved a different preference.
  Open Control Centre using the sliders beside the uptime display to change
  the appearance or accent colour. Settings also saves these choices in `/SETTINGS.CFG`.
  Reopen an application to pick up a new palette.

[File menu](documentation/screenshots/gfx-menu.png) ·
[Control Centre](documentation/screenshots/gfx-control-centre.png) ·
[Minimised window](documentation/screenshots/gfx-minimised.png)

## Browse files

![Files displaying the root of the FAT32 volume](documentation/screenshots/gfx-files.png)

Select a location in the sidebar or double-click a folder. The toolbar
arrows move back and forward through your last 16 locations. The up arrow
takes you to the parent folder. In list view, click **Name** or **Size** to
sort, and click again to reverse the order. Folders stay together at the top.

Select a file for its type, size and a short text preview. Binary files show
metadata. Press **Space** for Quick Look, use the arrows to browse the other
items and press Space again to return to your selection.

![Quick Look showing the selected file](documentation/screenshots/gfx-quicklook.png)

Use **G** to switch to [grid view](documentation/screenshots/gfx-grid.png).
The information button toggles the details pane. Search filters
names in the current folder and ignores case. The list and grid show up to
128 entries per directory, with a warning if the listing is incomplete.

| Key | Action |
| --- | --- |
| Arrow keys | Move the selection, including by row in grid view |
| Home / End, Page Up / Page Down | Jump to an edge or move by a page |
| Enter | Open a folder or show file details |
| Space | Open or close Quick Look |
| Alt+Left / Alt+Right | Go back or forward through folder history |
| Backspace | Go to the parent folder, or edit an active search |
| / | Start filtering the current folder |
| Escape | Close Quick Look, dismiss a dialog, clear the filter or hide details |
| G, I | Toggle grid view or the details pane |
| N, R | Create a folder or rename the selected item |
| C, V | Copy a file and paste it in another folder |
| Delete | Ask for confirmation before permanent deletion |
| Q | Quit Files |

When typing in a field, letters go into the field. Right-click an item for
Open, Rename, Copy and Delete. Paste refuses to overwrite an existing file.
EchOS supports renaming within one folder. To move a file between folders,
copy it, verify the destination and then delete the original. Only empty
folders can be removed.

## Browser

Press **Ctrl+Space**, type **Browser**, then press **Enter**. Use **Ctrl+L**
to enter a new address such as `/hello.txt`, `about:home` or an
`http://` URL. Press **Enter** to load it. Use **Alt+Left** and
**Alt+Right** for history, and **Page Up** and **Page Down** to scroll.

For a networked live session, build with `make live-iso` and run

```sh
ECHOS_NET=1 ECHOS_ISO=build/echOS-Live.iso ECHOS_DISK=none scripts/run-qemu.sh bios
```

Use `uefi` instead of `bios` for UEFI. The live system requests a DHCP
lease on VirtIO Ethernet. Local files work offline.

Browser displays text and basic HTML links. HTTP uses port 80 and is
unencrypted. Avoid sensitive data. HTTPS, redirects, JavaScript, CSS,
images and forms are unsupported. Responses are limited to 32 KiB
including headers. The browser may pause while waiting for a server.
