#ifndef ADBCOMMAND_H
#define ADBCOMMAND_H

#include <QStringList>

#include "processdetails.h"

namespace AdbCommand {

inline QStringList listDevices()
{
    return QStringList() << "devices" << "-l";
}

inline QStringList getDeviceModel(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "getprop" << "ro.product.model";
}

// logcat, from @p since ("MM-DD hh:mm:ss.mmm") when given. adb quotes logcat
// arguments for the device shell itself, so the space needs no escaping.
inline QStringList startLogcat(const QString &deviceId, const QString &since = QString())
{
    QStringList args = QStringList() << "-s" << deviceId << "logcat" << "-v" << "threadtime";
    if (!since.isEmpty())
        args << "-T" << since;
    return args;
}

// Block until the device is online, then print its boot id; a different id
// than before means it rebooted.
inline QStringList waitForBootId(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "wait-for-device"
                         << "shell" << "cat" << "/proc/sys/kernel/random/boot_id";
}

inline QStringList startDmesg(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "dmesg" << "-w";
}

inline QStringList clearDmesg(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "dmesg" << "-c";
}

inline QStringList clearLogcat(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "logcat" << "-c";
}

inline QStringList listSettings(const QString &deviceId, const QString &namespace_)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "list" << namespace_;
}

inline QStringList getSetting(const QString &deviceId, const QString &namespace_, const QString &setting)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "get" << namespace_ << setting;
}

inline QStringList putSetting(const QString &deviceId, const QString &namespace_, const QString &setting, const QString &value)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << namespace_ << setting << value;
}

inline QStringList listProperties(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "getprop";
}

inline QStringList getProperty(const QString &deviceId, const QString &property)
{
    return QStringList() << "-s" << deviceId << "shell" << "getprop" << property;
}

inline QStringList setProperty(const QString &deviceId, const QString &property, const QString &value)
{
    return QStringList() << "-s" << deviceId << "shell" << "setprop" << property << value;
}

// Datalogic configuration manager: adb shell cmd configuration_manager <args...>
// Arguments reach the device shell joined by spaces, so values must already
// be shell-quoted (ConfigurationManagerOutput::setCommands does that).
inline QStringList configurationManager(const QString &deviceId, const QStringList &args)
{
    return QStringList() << "-s" << deviceId << "shell" << "cmd" << "configuration_manager" << args;
}

inline QStringList listPropertyDefinitions(const QString &deviceId)
{
    return configurationManager(deviceId, {QStringLiteral("list"), QStringLiteral("--json")});
}

// Processes by pid, for turning a log line pid into the app that wrote it.
// `-o PID,NAME` is toybox (Android 8+); older devices print the classic
// USER PID PPID ... NAME columns, which the parser also understands.
inline QStringList listProcesses(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "ps" << "-A" << "-o" << "PID,NAME";
}

// Everything the Processes tab needs, in one round trip: the clocks, ps,
// every /proc/<pid>/stat (start time and parent), getprop (init's service
// states, pids and first-start times) and, with @p withLogs, init's lines
// from the kernel log plus the lifecycle and crash lines logcat still holds.
// Each section opens with an "@@TLP_<NAME>" line (ProcessSnapshotParser);
// the marker also lets the parser hide this command's own shell from the tree.
inline QStringList processSnapshot(const QString &deviceId, bool withLogs)
{
    QString script = QStringLiteral(
        "echo @@TLP_CLOCK; cat /proc/uptime; date +%s.%N; date +%z; "
        "cat /proc/sys/kernel/random/boot_id; "
        "echo @@TLP_PS; ps -A -o PID,PPID,USER,LABEL,NAME,ARGS; "
        "echo @@TLP_STAT; cat /proc/[0-9]*/stat 2>/dev/null; "
        "echo @@TLP_PROP; getprop; ");
    if (withLogs) {
        script += QStringLiteral(
            "echo @@TLP_DMESG; dmesg 2>/dev/null | head -n 1; "
            "dmesg 2>/dev/null | grep -E 'init: |suppressed due to ratelimiting'; "
            "echo @@TLP_EVENTS; logcat -d -b events -v epoch 2>/dev/null"
            " | grep -E 'am_proc_start|am_proc_died|am_kill|am_crash|am_anr'; "
            "echo @@TLP_CRASH; logcat -d -b crash -v epoch 2>/dev/null"
            " | grep -E 'Fatal signal|Process: |>>> '; ");
    }
    script += QStringLiteral("echo @@TLP_END");
    return QStringList() << "-s" << deviceId << "shell" << script;
}

// Signal every process named @p processName, as `adb shell killall <name>`
// does — SIGTERM, or SIGKILL with @p force. -v reports each pid it reached.
// The name reaches the device shell single-quoted: names like
// "app.foo:remote" or "android.hardware.x@1.0-service" are taken literally.
inline QString shellQuote(const QString &text)
{
    QString quoted = text;
    quoted.replace(QLatin1Char('\''), QLatin1String("'\\''"));
    return QLatin1Char('\'') + quoted + QLatin1Char('\'');
}

inline QStringList killAll(const QString &deviceId, const QString &processName, bool force)
{
    QString command = QStringLiteral("killall -v ");
    if (force)
        command += QStringLiteral("-9 ");
    command += shellQuote(processName);
    return QStringList() << "-s" << deviceId << "shell" << command;
}

// Everything the Processes tab shows about ONE process, in one round trip
// (ProcessDetailsParser reads it):
//  - runtime: /proc/<pid>/status, stat, oom, cgroups, open files, and every
//    thread's stat twice, half a second apart, for the CPU it uses now; then
//    each thread's wchan and kernel stack (adb root);
//  - RAM: smaps_rollup, the mappings by object (showmap, else raw smaps),
//    its DMA-BUFs (dmabuf_dump) — read between the two CPU samples, as they
//    cost the reader CPU, not the process — then `dumpsys meminfo <pid>`
//    (after: it makes an app work), /proc/meminfo and memory pressure;
//  - crashes: its AndroidRuntime / DEBUG / libc lines in the logcat crash
//    buffer, the tombstones and ANR traces whose command line is its own
//    (header and crashing backtrace / main thread only), and for an app the
//    exit records ActivityManager keeps (dumpsys activity exit-info);
//  - SELinux: avc denials in the kernel log and the logcat events buffer
//    (where logd's auditd puts the kernel's and servicemanager's) that name
//    one of its pids or tids, its context or its thread name — the parser
//    narrows them down.
inline QStringList processDetails(const QString &deviceId, const ProcessDetailsRequest &request)
{
    QStringList pids;
    for (int pid : request.pids)
        pids << QString::number(pid);

    // One line each: they become shell and awk variables.
    auto line = [](QString text) {
        text.replace(QLatin1Char('\n'), QLatin1Char(' ')).replace(QLatin1Char('\r'), QLatin1Char(' '));
        return shellQuote(text.trimmed());
    };
    QString script;
    script += QStringLiteral("P=") + QString::number(qMax(0, request.pid));
    script += QStringLiteral("; N=") + line(request.name);
    script += QStringLiteral("; A=") + line(request.args);
    script += QStringLiteral("; L=") + line(request.label);
    script += QStringLiteral("; C=") + line(request.comms.join(QLatin1Char('|')));
    script += QStringLiteral("; PIDS=") + shellQuote(QLatin1Char(',') + pids.join(QLatin1Char(',')) + QLatin1Char(','));
    script += QStringLiteral("; APP=") + (request.app ? QLatin1Char('1') : QLatin1Char('0'));
    script += QStringLiteral("; K=") + (request.kernelThread ? QLatin1Char('1') : QLatin1Char('0'));
    script += QLatin1Char('\n');
    // A denial is kept when the pid after "avc:" (kernel lines) or the line's
    // own pid (logcat) is one of ours, or it names our context or thread name.
    script += QStringLiteral(
        R"SH(F='{k="";s=substr($0,index($0,"avc:"));if(match(s,/ pid=[0-9]+/))k=substr(s,RSTART+5,RLENGTH-5);else if($1~/^[0-9]+\.[0-9]+$/)k=$2;)SH"
        R"SH(if(k!=""&&index(p,","k",")){print;next}if(l!=""&&index($0,"scontext="l" ")){print;next})SH"
        R"SH(n=split(c,cs,"|");for(i=1;i<=n;i++)if(cs[i]!=""&&index($0,"comm=\""cs[i]"\"")){print;next}}')SH"
        "\n");
    script += QStringLiteral(R"SH(echo @@TLP_CLOCK; cat /proc/uptime; date +%s.%N; date +%z
echo @@TLP_SELINUX; getenforce 2>/dev/null
if [ "$P" -gt 0 ] && [ -d /proc/$P ]; then
echo @@TLP_STATUS; cat /proc/$P/status 2>/dev/null
echo @@TLP_PSTAT; cat /proc/$P/stat 2>/dev/null
echo @@TLP_OOM; cat /proc/$P/oom_score_adj /proc/$P/oom_score 2>/dev/null
echo @@TLP_CGROUP; cat /proc/$P/cgroup 2>/dev/null
echo @@TLP_FDS; ls /proc/$P/fd 2>/dev/null | wc -l
echo @@TLP_T0; cat /proc/uptime /proc/$P/task/*/stat 2>/dev/null
if [ "$K" != 1 ]; then
echo @@TLP_ROLLUP; cat /proc/$P/smaps_rollup 2>/dev/null
if command -v showmap >/dev/null 2>&1; then echo @@TLP_SHOWMAP; showmap $P 2>/dev/null
else echo @@TLP_SMAPS; cat /proc/$P/smaps 2>/dev/null; fi
if command -v dmabuf_dump >/dev/null 2>&1; then echo @@TLP_DMABUF; dmabuf_dump $P 2>/dev/null | grep -e 'PROCESS TOTAL' -e 'not found'; fi
fi
sleep 0.3
echo @@TLP_T1; cat /proc/uptime /proc/$P/task/*/stat 2>/dev/null
echo @@TLP_WCHAN; grep -H '' /proc/$P/task/*/wchan 2>/dev/null
echo @@TLP_KSTACK; grep -H '' /proc/$P/task/*/stack 2>/dev/null
PIDS="$PIDS$(ls /proc/$P/task 2>/dev/null | tr '\n' ',')"
if [ "$K" != 1 ]; then echo @@TLP_MEMINFO; dumpsys meminfo $P 2>/dev/null; fi
fi
echo @@TLP_SYSMEM; grep -e '^MemTotal:' -e '^MemAvailable:' -e '^SwapTotal:' -e '^SwapFree:' /proc/meminfo
echo @@TLP_PRESSURE; cat /proc/pressure/memory 2>/dev/null
if [ "$K" != 1 ]; then
echo @@TLP_CRASH
logcat -d -b crash -v epoch 2>/dev/null | grep -E ' (AndroidRuntime|DEBUG|libc) *: '
for f in /data/tombstones/tombstone_[0-9][0-9]; do
[ -f "$f" ] || continue
c=$(grep -m1 -F ' >>> ' "$f"); c=${c#* >>> }; c=${c% <<<*}
[ -n "$c" ] || continue
case "$c" in "$A"|"$N"|"$N "*|*/"$N"|*/"$N "*) ;; *) continue;; esac
echo "@@TLP_TOMBSTONE $(stat -c %Y "$f") $f"
awk '/^backtrace:/{b=1} b&&NF==0{exit} {print}' "$f"
done
for f in /data/anr/anr_*; do
[ -f "$f" ] || continue
c=$(grep -m1 '^Cmd line: ' "$f"); c=${c#Cmd line: }
[ -n "$c" ] || continue
[ "$c" = "$N" ] || [ "$c" = "$A" ] || continue
echo "@@TLP_ANR $(stat -c %Y "$f") $f"
head -n 1 "$f"
awk '/^Cmd line: /{if(s&&$0!=f)exit;if(!s){s=1;f=$0}} /^libdebuggerd_client:/&&!e{print;e=1} s&&/^sysTid=/&&!we{print;wp=1} wp&&/^----- end/{we=1} /^"main"/{m=1} m&&NF==0{exit} m{print}' "$f"
done
if [ "$APP" = 1 ]; then
echo @@TLP_EXITS
dumpsys activity exit-info 2>/dev/null | awk -v w="process=$N " '/timestamp=/{t=$0;next} index($0,w){print t;print;if((getline l)>0)print l}'
fi
fi
echo @@TLP_AVCK
dmesg 2>/dev/null | grep -F 'avc: ' | awk -v p="$PIDS" -v l="$L" -v c="$C" "$F"
echo @@TLP_AVCE
logcat -d -b events -v epoch 2>/dev/null | grep -F 'avc: ' | awk -v p="$PIDS" -v l="$L" -v c="$C" "$F"
echo @@TLP_END)SH");
    return QStringList() << "-s" << deviceId << "shell" << script;
}

// A text file from the device as it is (a tombstone, an ANR trace).
inline QStringList readDeviceFile(const QString &deviceId, const QString &path)
{
    return QStringList() << "-s" << deviceId << "exec-out" << "cat" << path;
}

inline QStringList listDumpsysServices(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "dumpsys" << "-l";
}

// cradle_manager commands: adb shell cmd cradle_manager <args...>
inline QStringList cradleCommand(const QString &deviceId, const QStringList &args)
{
    return QStringList() << "-s" << deviceId << "shell" << "cmd" << "cradle_manager" << args;
}

// Battery level: `adb shell dumpsys battery`
inline QStringList getBatteryInfo(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "dumpsys" << "battery";
}

// WiFi IP address: `adb shell ip route`
inline QStringList getIpRoute(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "ip" << "route";
}

// Reboot device
inline QStringList rebootDevice(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "reboot";
}

// Reboot to sideload
inline QStringList rebootSideload(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "reboot" << "sideload";
}

// Reboot to bootloader
inline QStringList rebootBootloader(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "reboot" << "bootloader";
}

// Stay awake: settings put global stay_on_while_plugged_in <0|15>
// 15 = stay on for USB+AC+wireless; 0 = off
inline QStringList stayAwake(const QString &deviceId, bool enabled = true)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << "global"
                         << "stay_on_while_plugged_in" << (enabled ? "15" : "0");
}

// Allow mock modem: setprop persist.radio.allow_mock_modem <true|false>
inline QStringList setMockModem(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "setprop"
                         << "persist.radio.allow_mock_modem" << (enabled ? "true" : "false");
}

// Verify ADB installs: settings put global verifier_verify_adb_installs <0|1>
inline QStringList setVerifyAdbInstalls(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << "global"
                         << "verifier_verify_adb_installs" << (enabled ? "1" : "0");
}

// System locale: setprop persist.sys.locale <locale>
inline QStringList setSystemLocale(const QString &deviceId, const QString &locale)
{
    return QStringList() << "-s" << deviceId << "shell" << "setprop"
                         << "persist.sys.locale" << locale;
}

// Time format 12/24: settings put system time_12_24 <12|24>
inline QStringList setTimeFormat(const QString &deviceId, bool use24h)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << "system"
                         << "time_12_24" << (use24h ? "24" : "12");
}

// Kernel version: cat /proc/version
inline QStringList getKernelVersion(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "cat" << "/proc/version";
}

// WiFi status: settings get global wifi_on
inline QStringList getWifiStatus(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "get" << "global" << "wifi_on";
}

// Volume up key event
inline QStringList volumeUp(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "input" << "keyevent" << "KEYCODE_VOLUME_UP";
}

// Volume down key event
inline QStringList volumeDown(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "input" << "keyevent" << "KEYCODE_VOLUME_DOWN";
}

// Connect to WiFi network (Android 11+)
inline QStringList connectWifi(const QString &deviceId, const QString &ssid, const QString &password)
{
    return QStringList() << "-s" << deviceId << "shell" << "cmd" << "wifi"
                         << "connect-network" << ssid << "wpa2" << password;
}

// Enable ADB over TCP/IP on device
inline QStringList tcpip(const QString &deviceId, quint16 port = 5555)
{
    return QStringList() << "-s" << deviceId << "tcpip" << QString::number(port);
}

// Connect to device over network
inline QStringList connectDevice(const QString &host, quint16 port = 5555)
{
    return QStringList() << "connect" << QString("%1:%2").arg(host).arg(port);
}

// Restart adbd with root privileges
inline QStringList root(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "root";
}

// Restart adbd without root privileges
inline QStringList unroot(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "unroot";
}

// Reboot to fastboot
inline QStringList rebootFastboot(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "reboot" << "fastboot";
}

// Power key input
inline QStringList powerKey(const QString &deviceId)
{
    return QStringList() << "-s" << deviceId << "shell" << "input" << "keyevent" << "KEYCODE_POWER";
}

// ── Display tab ─────────────────────────────────────────────────────────────

// Auto-rotate screen: settings put system accelerometer_rotation 0|1
inline QStringList setAutoRotate(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << "system"
                         << "accelerometer_rotation" << (enabled ? "1" : "0");
}

// Show touches: settings put system show_touches 0|1
inline QStringList setShowTouches(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << "system"
                         << "show_touches" << (enabled ? "1" : "0");
}

// Pointer location overlay: settings put system pointer_location 0|1
inline QStringList setPointerLocation(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << "system"
                         << "pointer_location" << (enabled ? "1" : "0");
}

// Dark mode: cmd uimode night yes|no
inline QStringList setDarkMode(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "cmd" << "uimode"
                         << "night" << (enabled ? "yes" : "no");
}

// Force RTL layout: setprop debug.force_rtl <true|false> (and settings global setting)
inline QStringList setForceRtl(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << "global"
                         << "debug.force_rtl" << (enabled ? "1" : "0");
}

// Skip / restore animations (sets all 3 scales). 0 = off, 1 = normal
inline QStringList setAnimationsEnabled(const QString &deviceId, bool enabled)
{
    const QString v = enabled ? "1" : "0";
    return QStringList() << "-s" << deviceId << "shell"
                         << QString("settings put global window_animation_scale %1 ; "
                                    "settings put global transition_animation_scale %1 ; "
                                    "settings put global animator_duration_scale %1").arg(v);
}

// ── Device Settings tab additions ───────────────────────────────────────────

// Wi-Fi enable/disable: svc wifi enable|disable
inline QStringList setWifiEnabled(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "svc" << "wifi"
                         << (enabled ? "enable" : "disable");
}

// Bluetooth enable/disable: svc bluetooth enable|disable (Android 12+)
inline QStringList setBluetoothEnabled(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "svc" << "bluetooth"
                         << (enabled ? "enable" : "disable");
}

// Airplane mode: cmd connectivity airplane-mode enable|disable
inline QStringList setAirplaneMode(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "cmd" << "connectivity"
                         << "airplane-mode" << (enabled ? "enable" : "disable");
}

// Auto NTP time: settings put global auto_time 0|1
inline QStringList setAutoTime(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << "global"
                         << "auto_time" << (enabled ? "1" : "0");
}

// NFC enable/disable: svc nfc enable|disable
inline QStringList setNfcEnabled(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "svc" << "nfc"
                         << (enabled ? "enable" : "disable");
}

// Battery saver: settings put global low_power 0|1
inline QStringList setBatterySaver(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << "global"
                         << "low_power" << (enabled ? "1" : "0");
}

// Developer Options on: settings put global development_settings_enabled 0|1
inline QStringList setDeveloperOptions(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << "global"
                         << "development_settings_enabled" << (enabled ? "1" : "0");
}

// ADB over Wi-Fi: settings put global adb_wifi_enabled 0|1
inline QStringList setAdbWifi(const QString &deviceId, bool enabled)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << "global"
                         << "adb_wifi_enabled" << (enabled ? "1" : "0");
}

// Allow hidden APIs: settings put global hidden_api_policy 1 (allow) | 0 (default)
inline QStringList setHiddenApiAllow(const QString &deviceId, bool allow)
{
    return QStringList() << "-s" << deviceId << "shell" << "settings" << "put" << "global"
                         << "hidden_api_policy" << (allow ? "1" : "0");
}

} // namespace AdbCommand

#endif // ADBCOMMAND_H
