# ToolLogPro

A Qt 6 desktop tool for Android developers and testers: stream and analyse `adb logcat` / kernel logs, inspect and change device settings, run `dumpsys`, manage Datalogic SDK configuration properties and cradles, and control one or many devices from one window.

The left sidebar has five tabs: **Logcat**, **Android**, **Processes**, **SDK** and **Devices**.

## Demo

- Full walkthrough: `demo/ToolLogPro_demo_full.mp4`
- One clip per feature: `demo/clips/01_overview.mp4` … `11_settings_theme.mp4`
- Voice-over script with timestamps: `demo/NARRATION.md`

## Features

### General
- **Device selector**: lists online and remembered offline devices; add a device by serial, forget offline ones. A dot shows the connection state.
- **Status bar**: encoding, line count, memory use, connected devices, monitor state, and a one-click **Light / Dark** theme toggle.
- **Settings dialog** (gear icon): log/output font, visible log columns, reset filter history, theme (Dark / Light / Auto).
- **Keyboard shortcuts**: `F1` lists them all (copy rows with `Ctrl+C`, filter history with `Up/Down`, …).

### Logcat tab
- **Live capture**: `Logcat` streams `adb logcat`; `Kernel` streams `dmesg -w` (needs root). If the device is offline, the capture waits and starts as soon as it comes online.
- **Follow reboots**: keeps capturing across reboots/disconnects and marks each gap in the log.
- **Open / save logs**: load threadtime or brief log files, save the buffer to a file.
- **Filter query**: words search Tag and Message. Supports `a | b` (OR), `-word` (exclude), `"exact phrase"`, `tag:` / `msg:` / `pkg:` / `pid:` / `tid:` fields, `tag=` exact match and `( )` groups. Hover the box for the syntax.
- **Quick filters**: right-click a Tag, Package, PID or TID cell to filter by it or exclude it; `▾ App` filters by an app running on the device.
- **Minimum level** (V/D/I/W/E/A) and **time range** (`HH:MM:SS[.mmm]`).
- **Highlight**: colour matching words and jump to the next/previous match.
- **Marked lines**: double-click rows to mark them; the Marked panel shows the time delta (ΔT) between marks, and any mark can be set as the start time. Click a mark to jump back to it; save marked lines to a file.
- **Crash / ANR detection**: `FATAL EXCEPTION`, native crashes (`Fatal signal`, tombstones) and `ANR in …` are marked automatically; `⚠ Crashes` jumps between them.
- **Split view**: a second pane (B) with its own data and filters, e.g. a live capture next to a saved file. `⇄ Sync` applies filter changes to both panes.
- **Table tools**: choose columns, auto-scroll, fit rows, view full cell content, copy rows.

### Android tab
- **Settings table**: all `system`, `secure` and `global` settings, with a filter (`wifi value=1 ns:secure`) and in-place editing written back to the device.
- **System properties table**: all `getprop` values, filterable and editable.
- **Live monitor**: re-fetches a table every N ms and highlights values that change.
- **Dumpsys**: run any service (with autocomplete) or one-click presets (`meminfo`, `battery`, `activity`, …); find in output with a results list; **Snapshot + Diff** to see what changed; save output; run any raw `adb` command.

### Processes tab
- **Process tree**: every process under its parent, from `init` (pid 1) down, with PID, init service, start time, restarts, crashes, state, user and SELinux label. Kernel threads (`kthreadd`, pid 2) are hidden unless ticked.
- **Timeline**: the same processes as bars on a time-since-boot axis, in the order they started — the boot sequence at a glance. Dashed lines mark when init first started key services (logd, zygote, surfaceflinger, adbd, …) and the span before adbd is shaded; a restarted service shows a dashed lead from its first start to the running instance; crashes, ANRs, restarts and exits are marked on the row. `Boot` frames the boot, `All` the whole uptime; `Ctrl+wheel` zooms, `Shift+wheel` pans. Search, ⚠ Issues and the details pane work in both views.
- **Boot order, even before adbd**: start times come from `/proc/<pid>/stat`, which keeps them for every running process — sort by **Started** to see the boot sequence. A line above the tree shows when init first started the key services (`ro.boottime.*`), e.g. `logd 1.75 s → zygote 4.93 s → … → adbd 6.59 s`.
- **Restarts**: a new pid between two readings, init's `starting service` lines in the kernel log, app starts in logcat, and `ro.boottime.<service>` older than the running process (shown as `≥1` when the logs no longer say how often).
- **Crashes**: Java and native crashes and ANRs from the logcat crash and events buffers and init's `exited` / `received signal` lines; crashed processes that are gone stay listed under **Not running**. Red = crashed, ANR, failed or waiting for init to restart it; amber = restarted.
- **Refresh** (`F5`) reads the device again — after installing an app or killing a process; **Live** refreshes every 3 s and reports new crashes and restarts in the status bar, whichever tab is open.
- **Search** by name, service, command line or PID — any PID the process had this boot, so a PID from an old log line still finds its process; `a | b` finds either, `Enter` jumps to the next match. **⚠ Issues** shows only processes that crashed or restarted.
- **Details** of the selected process, in tabs below the tree. Crash, SELinux, Runtime, RAM and Threads are read from the device when the process is selected (`Read again` re-reads them; Refresh and Live do not):
  - **Overview** — command line, parent, first and current start, every PID seen, and its history with boot and clock times.
  - **Crash** — why it died: Java and native crash stacks from the crash buffer, its tombstones and ANR traces (this and earlier boots), identical crashes grouped (`Java crash ×52`), and for apps ActivityManager's exit records (`LOW_MEMORY`, `APP CRASH`, `FREEZER`, …). `Save tombstone / ANR trace…` copies the whole file.
  - **SELinux** — its `avc: denied` lines from the kernel log and logcat, grouped by permission, target context and class, blocked ones first.
  - **Runtime** — state and the kernel function it waits in, CPU now (half-second sample) and in total, memory, open files, OOM score, scheduling, cgroups, capabilities and the main thread's kernel stack.
  - **RAM** — PSS (anon / file / shmem), USS, RSS and peak, swap, DMA-BUFs (graphics / camera buffers, not in PSS), its share of the device's RAM and memory pressure; the largest mappings by PSS (`showmap`, or `smaps` where there is none); Android's own breakdown (`dumpsys meminfo <pid>`: Java / native heap, code, graphics, objects); and a trend — every reading of the process (`Read again`) adds a point, so a leak shows as PSS that only grows.
  - **Threads** — every thread with its CPU now, priority, policy and kernel wait; select one for its kernel stack. Threads in `D` state are red.
- Right-click a process to filter the Logcat tab by its PIDs.
- **Kill** (right-click, in the tree or the timeline): `adb shell killall <name>`, or **Force kill** with `-9`, after a confirmation that says how many processes share the name, who starts it again (init, ActivityManager, or nobody) and warns for core processes (system_server, zygote, surfaceflinger, adbd, …). A shell script is killed by its script name, not `sh`. Two seconds later the tree is read again and the status bar says whether the process is gone, came back with a new PID, or still runs.
- Works best with `adb root` (the kernel log needs it) and read soon after boot, before the logs wrap; the status line says how far back they reach and warns when init lines were lost to printk rate limiting (`printk.devkmsg=on` keeps them).

### SDK tab (Datalogic devices)
- **Configuration properties** (`cmd configuration_manager`): list every property with value, default, type and notes; filter by name/type/value; show only changed, staged, writable, read-only, needs-reboot or unavailable properties.
- **Safe editing**: changes are staged until `Apply` (or applied immediately if chosen); discard, reset to default, reboot prompt when needed.
- **Property sets**: export/import JSON, save/load named sets in a local database.
- **Cradle**: query cradle info, firmware and update schedule; update cradle firmware.

### Devices tab
- **Devices manager**: tick one or more devices to act on them together.
- **Dashboard**: manufacturer, model, Android/SDK version, build, security patch, kernel, ABI, battery, IP and network state.
- **Quick actions**: reboot (normal / bootloader / fastboot / sideload), volume, power key, ADB root/unroot, ADB over Wi-Fi.
- **Wi-Fi connect** and **firmware flashing** (runs the firmware folder's `download.sh`) on all selected devices.
- **Device configuration**: toggle settings (stay awake, Wi-Fi, Bluetooth, airplane mode, NFC, dark mode, animations, show touches, …), preview as JSON, then **Deploy** to the selected devices. Export/import JSON and save/load presets.
  - Only **ticked** settings are written: each setting has a tick box, and changing a setting ticks it. Settings that are not ticked are left as they are on the device, so deploying just *Stay Awake* changes nothing else. Deploy first lists what it will write and to which devices.
  - Export and presets keep only the ticked settings; importing a file or loading a preset ticks exactly the settings it contains. `Select all` / `Clear` tick or untick everything.
- **Run Command**: run one command on every ticked device at once. A plain command runs in the device shell (`getprop ro.build.fingerprint`, `dumpsys battery | grep level`); a line starting with `adb` runs as an adb command (`adb install -r app.apk`, `adb root`, `adb pull /data/x.log C:/logs/x_{serial}.log` — `{serial}` becomes each device's serial). Each device shows its result, exit code and time; the output is grouped by device, or shows one device alone when picked in the list. **Stop**, an optional timeout and **Save output…** are there too; `↑` / `↓` in the command box bring back earlier commands, as in a terminal.

## Requirements

- Qt 6.5+ (Core, Widgets, Concurrent, Sql) and CMake 3.19+
- `adb` on the `PATH`

## Build

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH=<path-to-Qt6>
cmake --build build --target ToolLogPro
```

A Linux AppImage build script is in `deploy/deploy.sh`.
