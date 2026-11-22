#include "processsnapshotparser.h"

#include <QHash>
#include <QRegularExpression>
#include <QStringList>

namespace {

using Kind   = ProcessEvent::Kind;
using Source = ProcessEvent::Source;

/** /proc reports times in USER_HZ ticks, 100 a second on Android. */
constexpr qint64  kMsPerTick = 10;
/** PF_KTHREAD in the flags field of /proc/<pid>/stat. */
constexpr quint64 kKernelThreadFlag = 0x00200000;
/** Fields after "(comm)" in /proc/<pid>/stat: state is 0, ppid 1, flags 6, starttime 19. */
constexpr int kStatState = 0, kStatPpid = 1, kStatFlags = 6, kStatStartTime = 19;

const QLatin1String kSectionPrefix("@@TLP_");

/** "12.3456" → 12345 ms; the fraction may have any number of digits. */
qint64 toMs(const QString &seconds, const QString &fraction)
{
    return seconds.toLongLong() * 1000
         + (fraction + QLatin1String("000")).left(3).toLongLong();
}

/** The output split into its sections, by name, in the order they came. */
QHash<QString, QStringList> splitSections(const QString &output)
{
    QHash<QString, QStringList> sections;
    QStringList *current = nullptr;
    const QStringList lines = output.split(QLatin1Char('\n'));
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        if (line.startsWith(kSectionPrefix)) {
            current = &sections[line.mid(kSectionPrefix.size()).trimmed()];
            continue;
        }
        if (current && !line.trimmed().isEmpty())
            current->append(line);
    }
    return sections;
}

void parseClock(const QStringList &lines, ProcessSnapshot &snapshot)
{
    static const QRegularExpression number(QStringLiteral(R"(^\s*(\d+)(?:\.(\d+))?)"));
    static const QRegularExpression uuid(QStringLiteral(R"(^[0-9a-fA-F-]{16,}$)"));
    static const QRegularExpression zone(QStringLiteral(R"(^([+-])(\d{2})(\d{2})$)"));

    qint64 epochMs = -1;
    for (const QString &line : lines) {
        const QString text = line.trimmed();
        if (uuid.match(text).hasMatch() && text.contains(QLatin1Char('-'))) {
            snapshot.bootId = text;
            continue;
        }
        if (const auto z = zone.match(text); z.hasMatch()) {
            const int minutes = z.captured(2).toInt() * 60 + z.captured(3).toInt();
            snapshot.utcOffsetMinutes = z.captured(1) == QLatin1String("-") ? -minutes : minutes;
            continue;
        }
        const QRegularExpressionMatch m = number.match(text);
        if (!m.hasMatch())
            continue;
        // /proc/uptime comes first, then the wall clock.
        if (snapshot.uptimeMs < 0)
            snapshot.uptimeMs = toMs(m.captured(1), m.captured(2));
        else if (epochMs < 0)
            epochMs = toMs(m.captured(1), m.captured(2));
    }
    if (snapshot.uptimeMs >= 0 && epochMs > 0)
        snapshot.bootEpochMs = epochMs - snapshot.uptimeMs;
}

void parseStat(const QStringList &lines, QVector<ProcessInfo> &processes,
               QHash<int, int> &indexByPid)
{
    for (const QString &line : lines) {
        // "pid (comm) state ppid ..." — comm may hold spaces and parentheses,
        // so the fields start after the LAST ") ".
        const int open  = line.indexOf(QLatin1Char('('));
        const int close = line.lastIndexOf(QLatin1String(") "));
        if (open <= 0 || close < open)
            continue;
        bool ok = false;
        const int pid = QStringView(line).left(open).trimmed().toInt(&ok);
        if (!ok)
            continue;
        const QStringList fields =
            line.mid(close + 2).split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (fields.size() <= kStatStartTime)
            continue;

        ProcessInfo info;
        info.pid     = pid;
        info.name    = line.mid(open + 1, close - open - 1);
        info.state   = fields.at(kStatState).isEmpty() ? QChar() : fields.at(kStatState).at(0);
        info.ppid    = fields.at(kStatPpid).toInt();
        info.startMs = fields.at(kStatStartTime).toLongLong() * kMsPerTick;
        info.kernelThread = pid == 2 || info.ppid == 2
                         || (fields.at(kStatFlags).toULongLong() & kKernelThreadFlag);
        indexByPid.insert(pid, processes.size());
        processes.append(info);
    }
}

/** Fills names, users and labels in; returns the pid of our own shell, or 0. */
int parsePs(const QStringList &lines, QVector<ProcessInfo> &processes,
            QHash<int, int> &indexByPid)
{
    static const QRegularExpression row(
        QStringLiteral(R"(^\s*(\d+)\s+(\d+)\s+(\S+)\s+(\S+)\s+(\S+)\s*(.*)$)"));

    int probePid = 0;
    for (const QString &line : lines) {
        const QRegularExpressionMatch m = row.match(line);
        if (!m.hasMatch())
            continue;   // the header, or a line it cannot read
        const int pid = m.captured(1).toInt();
        const QString args = m.captured(6).trimmed();
        if (args.contains(kSectionPrefix))
            probePid = pid;

        int index = indexByPid.value(pid, -1);
        if (index < 0) {
            // Started between the two reads: ps saw it, /proc/<pid>/stat did not.
            ProcessInfo info;
            info.pid  = pid;
            info.ppid = m.captured(2).toInt();
            info.kernelThread = pid == 2 || info.ppid == 2;
            index = processes.size();
            indexByPid.insert(pid, index);
            processes.append(info);
        }
        ProcessInfo &info = processes[index];
        info.user  = m.captured(3);
        info.label = m.captured(4);
        info.name  = m.captured(5);
        info.args  = args;
    }
    return probePid;
}

QVector<int> probeTree(int probePid, const QVector<ProcessInfo> &processes)
{
    QVector<int> pids;
    if (probePid <= 0)
        return pids;
    pids.append(probePid);
    // Pipes and subshells hang off the probe; walk until nothing new joins.
    for (bool grew = true; grew;) {
        grew = false;
        for (const ProcessInfo &p : processes) {
            if (pids.contains(p.ppid) && !pids.contains(p.pid)) {
                pids.append(p.pid);
                grew = true;
            }
        }
    }
    return pids;
}

void parseProps(const QStringList &lines, QHash<QString, ServiceInfo> &services)
{
    static const QRegularExpression prop(QStringLiteral(R"(^\[([^\]]+)\]: \[(.*)\]$)"));
    const QLatin1String state("init.svc."), pid("init.svc_debug_pid."), boot("ro.boottime.");

    QHash<QString, QString> pids, bootTimes;
    for (const QString &line : lines) {
        const QRegularExpressionMatch m = prop.match(line);
        if (!m.hasMatch())
            continue;
        const QString key = m.captured(1);
        if (key.startsWith(state)) {
            const QString name = key.mid(state.size());
            services[name].name  = name;
            services[name].state = m.captured(2);
        } else if (key.startsWith(pid)) {
            pids.insert(key.mid(pid.size()), m.captured(2));
        } else if (key.startsWith(boot)) {
            bootTimes.insert(key.mid(boot.size()), m.captured(2));
        }
    }
    // ro.boottime.init.* are init's own stages, not services: only names
    // init.svc.* knows are kept.
    for (auto it = services.begin(); it != services.end(); ++it) {
        it->pid = pids.value(it.key()).toInt();
        const QString ns = bootTimes.value(it.key());
        if (!ns.isEmpty())
            it->firstStartMs = ns.toLongLong() / 1000000;
    }
}

ProcessEvent initEvent(qint64 bootMs, Kind kind)
{
    ProcessEvent e;
    e.kind   = kind;
    e.source = Source::Dmesg;
    e.bootMs = bootMs;
    return e;
}

void parseDmesg(const QStringList &lines, ProcessSnapshot &snapshot)
{
    // "[  12.345678] init: ...", sometimes with "[    T1]"-style groups after the time.
    static const QRegularExpression line(
        QStringLiteral(R"(^\[\s*(\d+)\.(\d+)\](?:\[[^\]]*\])*\s*(.*)$)"));
    static const QRegularExpression suppressed(
        QStringLiteral(R"(^printk: (\S+): (\d+) output lines suppressed due to ratelimiting)"));
    static const QRegularExpression started(QStringLiteral(R"(^starting service '([^']+)'\.\.\.)"));
    static const QRegularExpression exited(
        QStringLiteral(R"(^Service '([^']+)' \(pid (\d+)\) exited with status (-?\d+)(.*)$)"));
    static const QRegularExpression signaled(
        QStringLiteral(R"(^Service '([^']+)' \(pid (\d+)\) (?:received|killed by) signal (\d+)(.*)$)"));
    static const QRegularExpression sending(
        QStringLiteral(R"(^Sending signal (\d+) to service '([^']+)' \(pid (\d+)\))"));
    static const QRegularExpression crashLoop(
        QStringLiteral(R"(process (?:with updatable components )?'([^']+)' exited (\d+) times)"));

    if (lines.isEmpty())
        return;
    snapshot.dmesgReadable = true;

    for (int i = 0; i < lines.size(); ++i) {
        const QRegularExpressionMatch m = line.match(lines.at(i));
        if (!m.hasMatch())
            continue;
        const qint64 ms = toMs(m.captured(1), m.captured(2));
        if (i == 0) {
            // The command prints the ring buffer's first line ahead of init's.
            snapshot.dmesgFromMs = ms;
            continue;
        }
        const QString text = m.captured(3);
        if (const auto s = suppressed.match(text); s.hasMatch()) {
            if (s.captured(1) == QLatin1String("init"))
                snapshot.dmesgSuppressed += s.captured(2).toInt();
            continue;
        }
        if (!text.startsWith(QLatin1String("init: ")))
            continue;
        const QString msg = text.mid(6);

        if (const auto s = started.match(msg); s.hasMatch()) {
            ProcessEvent e = initEvent(ms, Kind::Started);
            e.service = s.captured(1);
            snapshot.events.append(e);
        } else if (const auto x = exited.match(msg); x.hasMatch()) {
            ProcessEvent e = initEvent(ms, Kind::Exited);
            e.service = x.captured(1);
            e.pid     = x.captured(2).toInt();
            e.code    = x.captured(3).toInt();
            e.detail  = QStringLiteral("status %1").arg(x.captured(3));
            const QString more = x.captured(4).trimmed();
            if (!more.isEmpty())
                e.detail += QLatin1String(", ") + more;
            snapshot.events.append(e);
        } else if (const auto g = signaled.match(msg); g.hasMatch()) {
            ProcessEvent e = initEvent(ms, Kind::Signaled);
            e.service = g.captured(1);
            e.pid     = g.captured(2).toInt();
            const int signal = g.captured(3).toInt();
            e.code    = signal;
            e.detail  = QStringLiteral("signal %1").arg(signal);
            const QString name = ProcessSnapshotParser::signalName(signal);
            if (!name.isEmpty())
                e.detail += QStringLiteral(" (%1)").arg(name);
            snapshot.events.append(e);
        } else if (const auto k = sending.match(msg); k.hasMatch()) {
            ProcessEvent e = initEvent(ms, Kind::StopRequested);
            e.service = k.captured(2);
            e.pid     = k.captured(3).toInt();
            const int signal = k.captured(1).toInt();
            e.code    = signal;
            e.detail  = QStringLiteral("init sent signal %1").arg(signal);
            const QString name = ProcessSnapshotParser::signalName(signal);
            if (!name.isEmpty())
                e.detail += QStringLiteral(" (%1)").arg(name);
            snapshot.events.append(e);
        } else if (const auto c = crashLoop.match(msg); c.hasMatch()) {
            ProcessEvent e = initEvent(ms, Kind::CrashLoop);
            e.service = c.captured(1);
            e.detail  = msg.trimmed();
            snapshot.events.append(e);
        }
    }
}

/** Boot time of an epoch-stamped logcat line; -1 when the clocks are unknown. */
qint64 logBootMs(const ProcessSnapshot &snapshot, const QString &seconds, const QString &fraction)
{
    if (snapshot.bootEpochMs < 0)
        return -1;
    return toMs(seconds, fraction) - snapshot.bootEpochMs;
}

void parseEvents(const QStringList &lines, ProcessSnapshot &snapshot)
{
    // "  1795338674.139  2071  3373 I am_proc_died: [0,14837,com.foo,250,8]"
    static const QRegularExpression line(QStringLiteral(
        R"(^\s*(\d+)\.(\d+)\s+\d+\s+\d+\s+[VDIWEAF]\s+(am_\w+)\s*:\s*\[(.*)\]\s*$)"));

    for (const QString &text : lines) {
        const QRegularExpressionMatch m = line.match(text);
        if (!m.hasMatch())
            continue;
        const QString tag = m.captured(3);
        const QStringList f = m.captured(4).split(QLatin1Char(','));

        ProcessEvent e;
        e.source = Source::Events;
        e.bootMs = logBootMs(snapshot, m.captured(1), m.captured(2));
        // Fields as the event tags define them; trailing fields may carry commas.
        auto rest = [&f](int from) { return f.mid(from).join(QLatin1Char(',')).trimmed(); };
        if (tag == QLatin1String("am_proc_start") && f.size() >= 5) {
            // [user, pid, uid, process, type, component]
            e.kind    = Kind::Started;
            e.pid     = f.at(1).toInt();
            e.process = f.at(3);
            e.detail  = QStringLiteral("for %1 %2").arg(f.at(4), rest(5)).trimmed();
        } else if (tag == QLatin1String("am_proc_died") && f.size() >= 3) {
            // [user, pid, process, oom_adj, procstate]
            e.kind    = Kind::Died;
            e.pid     = f.at(1).toInt();
            e.process = f.at(2);
            if (f.size() >= 4)
                e.detail = QStringLiteral("oom_adj %1").arg(f.at(3));
        } else if (tag == QLatin1String("am_kill") && f.size() >= 3) {
            // [user, pid, process, oom_adj, reason]
            e.kind    = Kind::Killed;
            e.pid     = f.at(1).toInt();
            e.process = f.at(2);
            e.detail  = rest(4);
        } else if (tag == QLatin1String("am_crash") && f.size() >= 5) {
            // [pid, user, process, flags, exception, message, file, line, recoverable]
            e.kind    = Kind::JavaCrash;
            e.pid     = f.at(0).toInt();
            e.process = f.at(2);
            e.detail  = f.at(4);
            if (f.size() > 5 && !f.at(5).trimmed().isEmpty())
                e.detail += QLatin1String(": ") + f.at(5).trimmed();
        } else if (tag == QLatin1String("am_anr") && f.size() >= 3) {
            // [user, pid, process, flags, reason]
            e.kind    = Kind::Anr;
            e.pid     = f.at(1).toInt();
            e.process = f.at(2);
            e.detail  = rest(4);
        } else {
            continue;
        }
        if (e.bootMs >= 0 && (snapshot.eventsFromMs < 0 || e.bootMs < snapshot.eventsFromMs))
            snapshot.eventsFromMs = e.bootMs;
        snapshot.events.append(e);
    }
}

void parseCrashes(const QStringList &lines, ProcessSnapshot &snapshot)
{
    static const QRegularExpression line(QStringLiteral(
        R"(^\s*(\d+)\.(\d+)\s+(\d+)\s+\d+\s+[VDIWEAF]\s+(.*?)\s*: (.*)$)"));
    static const QRegularExpression fatal(QStringLiteral(
        R"(Fatal signal (\d+) \((\w+)\)(.*?)(?: in tid \d+ \(.*\))?, pid (\d+) \((.*)\)\s*$)"));
    static const QRegularExpression fatalShort(QStringLiteral(R"(Fatal signal (\d+) \((\w+)\))"));
    static const QRegularExpression java(QStringLiteral(R"(^Process: (.+?), PID: (\d+))"));
    static const QRegularExpression tombstone(
        QStringLiteral(R"(pid: (\d+), tid: \d+, name: .*?>>> (.*?) <<<)"));

    QHash<int, QString> commandByPid;
    for (const QString &text : lines) {
        const QRegularExpressionMatch m = line.match(text);
        if (!m.hasMatch())
            continue;
        const QString tag = m.captured(4);
        const QString msg = m.captured(5);

        ProcessEvent e;
        e.source = Source::Crash;
        e.bootMs = logBootMs(snapshot, m.captured(1), m.captured(2));

        if (tag == QLatin1String("AndroidRuntime")) {
            const QRegularExpressionMatch j = java.match(msg);
            if (!j.hasMatch())
                continue;
            e.kind    = Kind::JavaCrash;
            e.process = j.captured(1);
            e.pid     = j.captured(2).toInt();
            snapshot.events.append(e);
        } else if (tag == QLatin1String("DEBUG")) {
            // The tombstone names the full command line of the process that died.
            const QRegularExpressionMatch t = tombstone.match(msg);
            if (t.hasMatch())
                commandByPid.insert(t.captured(1).toInt(), t.captured(2).trimmed());
        } else if (msg.contains(QLatin1String("Fatal signal "))) {
            // libc logs this from the crashing process itself.
            e.kind = Kind::NativeCrash;
            e.pid  = m.captured(3).toInt();
            QString signal, signalText, extra;
            if (const auto f = fatal.match(msg); f.hasMatch()) {
                signal = f.captured(1);
                signalText = f.captured(2);
                extra = f.captured(3).trimmed();
                e.pid = f.captured(4).toInt();
                e.process = f.captured(5);
            } else if (const auto s = fatalShort.match(msg); s.hasMatch()) {
                signal = s.captured(1);
                signalText = s.captured(2);
            } else {
                continue;
            }
            if (extra.startsWith(QLatin1Char(',')))
                extra = extra.mid(1).trimmed();
            e.code   = signal.toInt();
            e.detail = QStringLiteral("signal %1 (%2)").arg(signal, signalText);
            if (!extra.isEmpty())
                e.detail += QLatin1String(", ") + extra;
            snapshot.events.append(e);
        }
    }

    // A native crash names its process by the 15-character thread name; the
    // tombstone has the real command line, so prefer that.
    for (ProcessEvent &e : snapshot.events) {
        if (e.kind == Kind::NativeCrash && commandByPid.contains(e.pid))
            e.process = commandByPid.value(e.pid);
    }
}

} // namespace

namespace ProcessSnapshotParser {

ProcessSnapshot parse(const QString &output)
{
    ProcessSnapshot snapshot;
    const QHash<QString, QStringList> sections = splitSections(output);

    parseClock(sections.value(QStringLiteral("CLOCK")), snapshot);

    QHash<int, int> indexByPid;
    parseStat(sections.value(QStringLiteral("STAT")), snapshot.processes, indexByPid);
    const int probePid = parsePs(sections.value(QStringLiteral("PS")),
                                 snapshot.processes, indexByPid);
    snapshot.probePids = probeTree(probePid, snapshot.processes);

    parseProps(sections.value(QStringLiteral("PROP")), snapshot.services);

    snapshot.logsRead = sections.contains(QStringLiteral("DMESG"))
                     || sections.contains(QStringLiteral("EVENTS"));
    parseDmesg(sections.value(QStringLiteral("DMESG")), snapshot);
    parseEvents(sections.value(QStringLiteral("EVENTS")), snapshot);
    parseCrashes(sections.value(QStringLiteral("CRASH")), snapshot);

    if (snapshot.processes.isEmpty())
        snapshot.error = QStringLiteral("The device returned no process table");
    return snapshot;
}

QHash<QString, QStringList> sections(const QString &output)
{
    return splitSections(output);
}

void parseClock(const QStringList &lines, ProcessSnapshot &snapshot)
{
    ::parseClock(lines, snapshot);
}

QString signalName(int signal)
{
    static const char *const kNames[] = {
        nullptr,   "SIGHUP",  "SIGINT",    "SIGQUIT", "SIGILL",  "SIGTRAP", "SIGABRT",
        "SIGBUS",  "SIGFPE",  "SIGKILL",   "SIGUSR1", "SIGSEGV", "SIGUSR2", "SIGPIPE",
        "SIGALRM", "SIGTERM", "SIGSTKFLT", "SIGCHLD", "SIGCONT", "SIGSTOP", "SIGTSTP",
        "SIGTTIN", "SIGTTOU", "SIGURG",    "SIGXCPU", "SIGXFSZ", "SIGVTALRM", "SIGPROF",
        "SIGWINCH", "SIGIO",  "SIGPWR",    "SIGSYS",
    };
    constexpr int kCount = int(sizeof(kNames) / sizeof(kNames[0]));
    if (signal <= 0 || signal >= kCount)
        return QString();
    return QLatin1String(kNames[signal]);
}

bool isCrashSignal(int signal)
{
    switch (signal) {
    case 4:  // SIGILL
    case 5:  // SIGTRAP
    case 6:  // SIGABRT
    case 7:  // SIGBUS
    case 8:  // SIGFPE
    case 11: // SIGSEGV
    case 31: // SIGSYS
        return true;
    default:
        return false;
    }
}

} // namespace ProcessSnapshotParser
