# Unreal Engine Wayland fix

Run Unreal Editor on native Wayland with `SDL_VIDEO_WAYLAND_SCALE_TO_DISPLAY=1`. The launcher uses the focused Hyprland output to choose SDL's startup display when it can, which helps Slate pick the right startup DPI. The helper fixes incorrectly sized warning dialogs, makes **Dismiss** usable, and repairs Slate's cached position for regular editor windows when clicks miss near the edges.

Tested on **Unreal Engine 5.8.3 and 5.9.0 with bundled SDL 3.4.4**, on Hyprland at 1.6× display scale. SDL/Wayland fixes apply to other Unreal builds using SDL3. Slate hit-test repair only enables for verified x86-64 build profiles. Builds using SDL2 need a separate adapter. It does not patch Unreal Engine files. It does not fix a submenu that Unreal places to the left of its parent menu, which can still overlap the parent; see [Submenus can overlap their parent menu](#submenus-can-overlap-their-parent-menu).

## Setup

Run the commands in Bash from this repo. You need a Linux Unreal Engine installation with its bundled SDL headers, a Wayland session, and `gcc`. The focused-output feature also needs `hyprctl` and `jq`; without them, SDL chooses the display. No `sudo` is needed.

### 1. Locate Unreal and check the version

```bash
engine="/path/to/Engine"
cat "$engine/Build/Build.version"
```

Set `engine` to your installation's `Engine` directory. Check that the bundled SDL is SDL3. The helper checks the SDL version, video driver, and library name at runtime. Other builds receive generic SDL/Wayland fixes; Slate hit-test repair requires a verified build profile.

### 2. Build the helper

```bash
gcc -std=c11 -Wall -Wextra -Werror -O2 -fPIC -shared \
    -I "$engine/Source/ThirdParty/SDL3/SDL-gui-backend/include" \
    src/dialogs.c -o lib/libue-wayland-fix.so -ldl

nm -D --defined-only lib/libue-wayland-fix.so
```

The export list should contain `SDL_CreateWindowWithProperties`, `SDL_GetGlobalMouseState`, `SDL_PollEvent`, `SDL_RaiseWindow`, `SDL_SetWindowMinimumSize`, `SDL_SetWindowPosition`, `SDL_SetWindowSize`, and `SDL_ShowWindow`. Build against the headers in your Unreal installation, since the helper interposes on Unreal's bundled SDL.

### 3. Back up and install

Close Unreal before replacing the helper. This backs up any existing files at the same install paths:

```bash
repo="$HOME/Work/unreal-wayland-fix"
fix="$repo/lib"
launcher="$HOME/Work/unreal-wayland-fix/bin/unreal-editor"
desktop="$HOME/.local/share/applications/unreal-engine.desktop"
backup=$(mktemp -d "$HOME/.unreal-wayland-backup.XXXXXX")

for file in "$launcher" "$repo/src/dialogs.c" "$fix/libue-wayland-fix.so" "$desktop"; do
    if [[ -f $file ]]; then
        cp -p -- "$file" "$backup/"
    fi
done
printf 'Backup: %s\n' "$backup"

mkdir -p "$(dirname "$launcher")" "$fix"
install -m 755 bin/unreal-editor "$launcher"
install -m 644 src/dialogs.c "$repo/src/dialogs.c"
( set -e
  staged=$(mktemp "$fix/.helper.XXXXXX")
  trap 'rm -f -- "$staged"' EXIT
  install -m 755 lib/libue-wayland-fix.so "$staged"
  cmp lib/libue-wayland-fix.so "$staged"
  mv -T --backup=numbered "$staged" "$fix/libue-wayland-fix.so"
)
bash -n "$launcher"
```

Keep the printed backup path. If your Unreal installation is in a different location, edit the default `engine_dir` in the installed launcher. For a one-off launch from a different path, use `UNREAL_ENGINE_DIR="$engine" "$launcher"`. Restart Unreal after changing the helper; an open editor keeps the old library loaded.

### 4. Launch and verify

```bash
"$HOME/Work/unreal-wayland-fix/bin/unreal-editor"
# Or open a project directly:
"$HOME/Work/unreal-wayland-fix/bin/unreal-editor" "/path/to/My Project/MyProject.uproject"
```

1. Look for `Using SDL video driver 'wayland'` in the startup log. On Hyprland, `hyprctl -j clients` should report `"xwayland": false` for the editor.
2. Open the File menu, choose a menu item, open the Content Drawer, and try toolbar buttons near the right and bottom edges.
3. If the project produces **Missing Project Settings!** warnings, move the pointer across them and click **Dismiss** on each. The helper logs `UE Wayland dialog workaround: fixed bounds ...` when it first applies equal bounds to a matching window.
4. On UE 5.9.0, open a Color Picker and test the color wheel, sliders, numeric fields, eyedropper, **OK**, and **Cancel**.

The tested project registered clicks on both warning windows and closed them. The two windows may still overlap because Hyprland places them. If your Hyprland config has a window-move binding, you can use it to try moving a warning aside. On the test machine, that binding was **Super + left drag**; dragging the warning itself was not verified.

If your project crashes on startup in `RHILockTexture`, see [Startup crash with the in-editor tutorial](#startup-crash-with-the-in-editor-tutorial).

### Verify the loaded helper and mouse hit testing

After launching through the desktop entry, run this in Bash. Compare the device and inode from both mappings; an editor left open during an upgrade can still use the previous file. If several editors are running, choose the PID for the project under test (`pgrep -ax UnrealEditor`).

```bash
python3 - "$(pgrep -nx UnrealEditor)" <<'PY'
import mmap, sys
from pathlib import Path

helper = Path.home() / 'Work/unreal-wayland-fix/lib/libue-wayland-fix.so'
with helper.open('rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ):
    for pid in ('self', sys.argv[1]):
        rows = Path('/proc', pid, 'maps').read_text().splitlines()
        print(pid, sorted({tuple(row.split()[3:5]) for row in rows if str(helper) in row}))
PY
```

**Confirmed at 1.6×:** a mouse click on **OK** in the revision-control dialog reached the same `SButton` on press and release. Unreal logged `Message dialog closed, result: Ok`. Before the fix, SDL and Slate agreed on the window origin `(-1600, 0)`, but the widget grid used `(0, 0)` and found no widget. After the fix the grid used the live window origin and found OK at `(605.5, 149)` within the dialog. These coordinates describe the test; they are not configuration values.

The grid correction uses verified x86-64 SlateCore profiles. UE 5.8.3 uses build ID `a2bdd73e12abeb6e46dd46b123164440f613a4dc`; UE 5.9.0 uses `8d8ddf3f480060583eeec12897e00e9c1ad59767`. For a marked top-level window under mouse focus, the helper checks that SDL and Slate agree on the origin before updating a stale root grid. It preserves the grid dimensions and window offset. Unknown builds keep the generic SDL fixes and skip private Slate memory access.

The Modeling Mode gear menu exposed a different mismatch at 1.6×: SDL placed the popup at desktop `y=978`, but Slate's window and grid both used `y=1041`. Pointer motion at local `y=146.8` hit `y=83.8`. For the focused native popup, the helper now sums SDL's parent-relative positions through the top-level window and corrects Slate's cached origin before testing the window bounds. The one-pixel rounding tolerance still applies. Live hover and submenu click verification on this build are pending.

**Pending on the grid-fix build:** open a toolbar dropdown, click **Dismiss** on a notification if available, click a control in a floating editor before and after moving it between monitors, and select an item in a nested menu near a display edge. Both test monitors use 1.6×; a move between them does not test mixed-scale behavior.

### Floating tool windows open tiny

On Hyprland, Unreal creates floating tool windows such as **Open Asset**, **Editor Preferences**, and **Project Settings** with a `63 × 31` minimum size. The compositor floats them at that minimum, so `Ctrl+P` opened **Open Asset** at `63 × 32` logical pixels.

The helper now raises the minimum size of parented Unreal windows to the size Slate requests, so those windows open at a usable size and stay resizable. On the tested build, `Ctrl+P` opened **Open Asset** at `787 × 858` instead of `63 × 32`. The minimum only stops a window from shrinking below its opening size; it does not cap it.

### Submenus can overlap their parent menu

Unreal creates menus as native Wayland `xdg_popup` windows and places them itself, which is why a menu now slides back on screen near a display edge. A submenu is a different case. When Unreal decides the submenu should open to the left, it sends a negative offset relative to the parent menu, and SDL clamps that offset into the parent window. The submenu then draws over its parent instead of beside it.

This is not a coordinate or width bug. On the tested build the parent menu requested `x = 1461` and SDL slid it to `1255`; the **Edit** submenu then requested `x = -429` relative to the parent, and SDL sent `1`. The overlap reproduces with the helper disabled, at 1.0× and 1.6× scale, with the editor inset from the display edge, and at narrower editor widths. Treat submenu placement as an engine limitation until Unreal sets the popup offset itself or draws those menus in-window.

### Optional: Add an application menu entry

```bash
mkdir -p "$HOME/.local/share/applications"
cp -i desktop/unreal-engine.desktop.in "$HOME/.local/share/applications/unreal-engine.desktop"
```

Edit the installed desktop entry. Replace `/absolute/path/to/home` in `Exec` and `TryExec`, and `/absolute/path/to/Engine` in `Icon`, with your actual paths. Desktop entries do not expand `~` or `$HOME`. If the engine is installed away from the launcher's default path, update the installed launcher as described above so the desktop entry can find it. If you have `desktop-file-validate`, run:

```bash
desktop-file-validate "$HOME/.local/share/applications/unreal-engine.desktop"
```

## Startup crash with the in-editor tutorial

On the tested build, `UEIntroProject` repeatedly crashed after the tutorial reload, while Slate was trying to upload a texture through `FVulkanDynamicRHI::RHILockTexture`. Disabling the **In-Editor Documentation** plugin avoided the crash in smoke tests. It skips the embedded tutorial for that session and leaves project settings intact. This is a workaround; the stack trace does not identify which component supplied the invalid texture.

### Launch UEIntroProject from the Wayland entry

Choose **UEIntroProject (Wayland)** in your application menu. Avoid selecting this project in Unreal's generic project picker. The picker starts `UnrealEditor` directly rather than calling `unreal-editor` again. Even if the wrapper opened the picker, it cannot add the project-specific flag to that new command line.

To create the project entry, copy your configured generic entry to `~/.local/share/applications/unreal-engine-ueintro.desktop` and set `Name=UEIntroProject (Wayland)`. Back up the project entry first if it already exists. Set its `Exec` line as shown, replacing `/absolute/path/to/home` with your home directory:

```ini
Exec="/absolute/path/to/repo/bin/unreal-editor" "/absolute/path/to/home/Documents/Unreal Projects/UEIntroProject/UEIntroProject.uproject" -DisablePlugins=InEditorDocumentation
```

Keep the explicit flag out of the generic entry. For direct wrapper launches, `~/Work/unreal-wayland-fix/tutorial-crash-project` can hold the absolute path to `UEIntroProject.uproject` on a single line. The wrapper adds the flag automatically only when the launch targets that file. The project entry passes the flag even without the marker.

### Verify the workaround

After launching **UEIntroProject (Wayland)**, check the current startup log:

```bash
log="$HOME/Documents/Unreal Projects/UEIntroProject/Saved/Logs/UEIntroProject.log"
grep -F 'LogInit: Command Line:' "$log" | grep -F -- '-DisablePlugins=InEditorDocumentation'
grep -E 'LogPluginManager: Mounting .*plugin InEditorDocumentation([[:space:]]|$)' "$log"
```

The first command should show the flag. The second should print nothing. Confirm the log also contains `Using SDL video driver 'wayland'`.

### Run once without the workaround

Close the editor and run the wrapper directly from Bash:

```bash
UNREAL_SKIP_TUTORIAL=0 "$HOME/Work/unreal-wayland-fix/bin/unreal-editor" \
    "$HOME/Documents/Unreal Projects/UEIntroProject/UEIntroProject.uproject"
```

This skips automatic flag injection for that launch and keeps native Wayland and SDL scaling. The project entry still passes the flag explicitly, so use the terminal command above when testing the tutorial. The startup crash may recur.

## How the helper works

- The launcher loads `libue-wayland-fix.so` only for Unreal and prepends it to any existing `LD_PRELOAD`. It preserves a nonempty `SDL_VIDEO_DISPLAY_PRIORITY`.
- `SDL_CreateWindowWithProperties` marks affected Wayland windows when SDL3 is active and the original SDL entry point comes from `libUnrealEditor-ApplicationCore.so`. It also restores SDL's popup display constraint for Wayland menu and tooltip windows, which Unreal disables. `SDL_SetWindowSize` pins matching 1×1-at-creation dialogs to their intended size using equal minimum and maximum bounds.
- `SDL_SetWindowPosition` ignores popup requests within one logical pixel of the last accepted request. Fractional display scaling can otherwise make Unreal alternate the popup position and visibly waggle the menu.
- For Vulkan top-level windows, including modals and floating editors, the helper queues a move event when SDL reports a nonzero origin after a show, resize, or zero-position request. Unreal resets its cached origin to zero on Wayland moves and reshapes, but uses the global SDL cursor to hit-test widgets. The event updates Slate's cache without moving the window. Popup menus and tooltips retain their parent-relative positioning. The parentless utility dialogs below keep their local-coordinate workaround instead.
- For marked, parentless utility dialogs only, `SDL_GetGlobalMouseState` returns window-local coordinates for hit testing, and `SDL_RaiseWindow` suppresses activation requests that can make the warnings repeatedly steal focus from each other.

Set `UE_WAYLAND_SLATE=off` to disable private Slate hooks while retaining SDL fixes. Set `UE_WAYLAND_DEBUG=1` to log the selected Slate profile or the generic fallback.

## Roll back

Close Unreal. Restore any backed-up files you replaced to their original paths:

| Backup file | Installed path |
| --- | --- |
| `unreal-editor` | `~/Work/unreal-wayland-fix/bin/unreal-editor` |
| `dialogs.c` | `~/Work/unreal-wayland-fix/src/dialogs.c` |
| `libue-wayland-fix.so` | `~/Work/unreal-wayland-fix/lib/libue-wayland-fix.so` |
| `unreal-engine.desktop` | `~/.local/share/applications/unreal-engine.desktop` |

For files created by this setup with no prior copy, remove those installed files instead. To undo the tutorial workaround, remove `~/Work/unreal-wayland-fix/tutorial-crash-project` and remove the explicit flag from the project entry, or delete that entry if you no longer need it. You can bypass the helper by launching `Engine/Binaries/Linux/UnrealEditor` directly from your Unreal installation.
