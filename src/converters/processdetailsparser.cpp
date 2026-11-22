#include "processdetailsparser.h"

#include "processsnapshotparser.h"

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QRegularExpression>
#include <QTimeZone>

#include <algorithm>

namespace {

using Kind   = CrashReport::Kind;
using Origin = CrashReport::Origin;

/** /proc times are in USER_HZ ticks, 100 a second on Android. */
constexpr qint64 kMsPerTick = 10;
/** Fields after "(comm)" in /proc/<pid>/stat (field number - 3). */
constexpr int kStatState = 0, kStatUtime = 11, kStatStime = 12, kStatPriority = 15,
              kStatNice = 16, kStatProcessor = 36, kStatRtPriority = 37, kStatPolicy = 38;
/** Two crashes with the same exception / signal and top frames are the same crash. */
constexpr int kSignatureFrames = 3;
/** A tombstone written this close to a crash-buffer crash of the same pid and tid is it. */
constexpr qint64 kSameCrashMs = 60000;

struct StatLine {
    int         pid = 0;
    QString     comm;
    QStringList fields;   ///< after "(comm)": state is [0]
};

/** "pid (comm) state ..." — comm may hold spaces and parentheses. */
bool parseStatLine(const QString &line, StatLine &out)
{
    const int open  = line.indexOf(QLatin1Char('('));
    const int close = line.lastIndexOf(QLatin1String(") "));
    if (open <= 0 || close < open)
        return false;
    bool ok = false;
    out.pid = QStringView(line).left(open).trimmed().toInt(&ok);
    if (!ok)
        return false;
    out.comm   = line.mid(open + 1, close - open - 1);
    out.fields = line.mid(close + 2).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    return out.fields.size() > kStatPolicy;
}

int field(const QStringList &fields, int index)
{
    return index < fields.size() ? fields.at(index).toInt() : 0;
}

/** "296777.40 874663.16" → 296777400. */
qint64 uptimeMs(const QString &line)
{
    const QString first = line.section(QLatin1Char(' '), 0, 0, QString::SectionSkipEmpty);
    bool ok = false;
    const double seconds = first.toDouble(&ok);
    return ok ? qint64(seconds * 1000.0 + 0.5) : -1;
}

/** Device local time "2026-11-22 20:02:54.043" (+ optional "+0700") → epoch ms. */
qint64 deviceTimeToEpochMs(const QString &text, int utcOffsetMinutes)
{
    static const QRegularExpression re(QStringLiteral(
        R"((\d{4})-(\d\d)-(\d\d)[ -](\d\d)[:-](\d\d)[:-](\d\d)(?:[.-](\d+))?(?:([+-])(\d\d)(\d\d))?)"));
    const QRegularExpressionMatch m = re.match(text);
    if (!m.hasMatch())
        return -1;
    const QDate date(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt());
    const QTime time(m.captured(4).toInt(), m.captured(5).toInt(), m.captured(6).toInt(),
                     (m.captured(7) + QLatin1String("000")).left(3).toInt());
    if (!date.isValid() || !time.isValid())
        return -1;
    int offset = utcOffsetMinutes;
    if (!m.captured(8).isEmpty()) {
        offset = m.captured(9).toInt() * 60 + m.captured(10).toInt();
        if (m.captured(8) == QLatin1String("-"))
            offset = -offset;
    }
    return QDateTime(date, time, QTimeZone::utc()).toMSecsSinceEpoch() - qint64(offset) * 60000;
}

QString baseName(const QString &command)
{
    const QString first = command.section(QLatin1Char(' '), 0, 0, QString::SectionSkipEmpty);
    return first.section(QLatin1Char('/'), -1);
}

/** True when a tombstone's / crash's command line is the requested process. */
bool commandMatches(const QString &command, const ProcessDetailsRequest &request)
{
    const QString cmd = command.trimmed();
    if (cmd.isEmpty())
        return false;
    return cmd == request.args || cmd == request.name
        || (!request.name.isEmpty() && baseName(cmd) == request.name)
        || (!request.args.isEmpty() && baseName(cmd) == baseName(request.args));
}

bool isFrame(const QString &line)
{
    static const QRegularExpression re(QStringLiteral(R"(^\s*#\d+ pc )"));
    return re.match(line).hasMatch();
}

/** The part of a frame that names the code: "nfc_nci_nxp_pn72xx.so (phNxp...+248)". */
QString frameKey(const QString &frame)
{
    QString text = ProcessDetailsParser::shortFrame(frame).trimmed();
    // "#01 pc 000000000002fa10  /vendor/lib64/x.so (f+248)" → "x.so (f+248)"
    const int path = text.indexOf(QLatin1Char('/'));
    if (path >= 0)
        text = text.mid(path).section(QLatin1Char('/'), -1);
    return text;
}

QString signalOf(const QString &title)
{
    static const QRegularExpression re(QStringLiteral(R"(\((SIG\w+)\))"));
    const QRegularExpressionMatch m = re.match(title);
    return m.hasMatch() ? m.captured(1) : title.section(QLatin1Char(','), 0, 0);
}

QString nativeSignature(const QString &title, const QStringList &lines)
{
    QStringList parts{QStringLiteral("native"), signalOf(title)};
    for (const QString &line : lines) {
        if (isFrame(line)) {
            parts << frameKey(line);
            if (parts.size() >= 2 + kSignatureFrames)
                break;
        }
    }
    return parts.join(QLatin1Char('|'));
}

QString stackSignature(const QString &prefix, const QString &head, const QStringList &lines)
{
    QStringList parts{prefix, head};
    for (const QString &line : lines) {
        const QString text = line.trimmed();
        if (text.startsWith(QLatin1String("at "))) {
            parts << text;
            if (parts.size() >= 2 + kSignatureFrames)
                break;
        }
    }
    return parts.join(QLatin1Char('|'));
}

/** The header, signal, abort message, cause and backtrace of a tombstone-like text. */
void readNativeLines(const QStringList &lines, CrashReport &report, QString &command)
{
    static const QRegularExpression pidLine(
        QStringLiteral(R"(^\s*pid: (\d+), tid: (\d+), name: .*?>>> (.*?) <<<)"));
    bool inBacktrace = false;
    QStringList frames, notes;
    for (const QString &raw : lines) {
        const QString text = raw.trimmed();
        if (const auto m = pidLine.match(raw); m.hasMatch()) {
            report.pid = m.captured(1).toInt();
            report.tid = m.captured(2).toInt();
            command    = m.captured(3).trimmed();
        } else if (text.startsWith(QLatin1String("signal ")) && report.title.isEmpty()) {
            report.title = text;
        } else if (text.startsWith(QLatin1String("Abort message:"))
                   || text.startsWith(QLatin1String("Cause:"))) {
            notes << text;
        } else if (text == QLatin1String("backtrace:")) {
            inBacktrace = true;
        } else if (inBacktrace && isFrame(raw)) {
            frames << ProcessDetailsParser::shortFrame(raw);
        } else if (inBacktrace && !frames.isEmpty()) {
            inBacktrace = false;   // the crashing thread's backtrace is the first one
        }
    }
    report.lines = notes;
    if (!frames.isEmpty())
        report.lines << QStringLiteral("backtrace:") << frames;
    if (report.title.isEmpty())
        report.title = QObject::tr("native crash");
    report.signature = nativeSignature(report.title, frames);
}

// ── Runtime ─────────────────────────────────────────────────────────────────

void readSample(const QStringList &lines, QHash<int, StatLine> &stats, qint64 &uptime)
{
    for (const QString &line : lines) {
        if (!line.contains(QLatin1Char('('))) {
            if (uptime < 0)
                uptime = uptimeMs(line);
            continue;
        }
        StatLine stat;
        if (parseStatLine(line, stat))
            stats.insert(stat.pid, stat);
    }
}

void parseRuntime(const QHash<QString, QStringList> &sections, ProcessDetails &d)
{
    if (!sections.contains(QStringLiteral("STATUS")) && !sections.contains(QStringLiteral("PSTAT")))
        return;
    d.running = true;

    for (const QString &line : sections.value(QStringLiteral("STATUS"))) {
        const int colon = line.indexOf(QLatin1Char(':'));
        if (colon > 0)
            d.status.insert(line.left(colon).trimmed(), line.mid(colon + 1).simplified());
    }
    const QStringList pstat = sections.value(QStringLiteral("PSTAT"));
    StatLine stat;
    if (!pstat.isEmpty() && parseStatLine(pstat.first(), stat))
        d.stat = stat.fields;

    const QStringList oom = sections.value(QStringLiteral("OOM"));
    if (!oom.isEmpty()) {
        bool ok = false;
        const int adj = oom.at(0).trimmed().toInt(&ok);
        if (ok) {
            d.oomScoreAdj = adj;
            d.haveOom = true;
        }
        if (oom.size() > 1)
            d.oomScore = oom.at(1).trimmed().toInt();
    }
    d.cgroups = sections.value(QStringLiteral("CGROUP"));
    const QStringList fds = sections.value(QStringLiteral("FDS"));
    if (!fds.isEmpty())
        d.openFiles = fds.first().trimmed().toInt();

    // Every thread twice, half a second apart: the CPU it uses now.
    QHash<int, StatLine> before, after;
    qint64 upBefore = -1, upAfter = -1;
    readSample(sections.value(QStringLiteral("T0")), before, upBefore);
    readSample(sections.value(QStringLiteral("T1")), after, upAfter);
    const QHash<int, StatLine> &now = after.isEmpty() ? before : after;
    const qint64 intervalMs = (upBefore >= 0 && upAfter > upBefore) ? upAfter - upBefore : 0;
    d.sampleSeconds = intervalMs / 1000.0;

    qint64 deltaTicks = 0;
    bool haveDelta = false;
    for (auto it = now.cbegin(); it != now.cend(); ++it) {
        const QStringList &f = it->fields;
        ThreadSample t;
        t.tid        = it->pid;
        t.name       = it->comm;
        t.state      = f.at(kStatState).isEmpty() ? QChar() : f.at(kStatState).at(0);
        t.cpuTicks   = f.at(kStatUtime).toLongLong() + f.at(kStatStime).toLongLong();
        t.priority   = field(f, kStatPriority);
        t.nice       = field(f, kStatNice);
        t.lastCpu    = field(f, kStatProcessor);
        t.rtPriority = field(f, kStatRtPriority);
        t.policy     = field(f, kStatPolicy);
        if (intervalMs > 0 && before.contains(t.tid) && &now == &after) {
            const QStringList &b = before.value(t.tid).fields;
            const qint64 ticks = t.cpuTicks - (b.at(kStatUtime).toLongLong() + b.at(kStatStime).toLongLong());
            t.cpuNowPercent = qMax<qint64>(0, ticks) * kMsPerTick * 100.0 / double(intervalMs);
            deltaTicks += qMax<qint64>(0, ticks);
            haveDelta = true;
        }
        d.threads.append(t);
    }
    if (haveDelta)
        d.cpuNowPercent = deltaTicks * kMsPerTick * 100.0 / double(intervalMs);

    // "/proc/<pid>/task/<tid>/wchan:<function>" and ".../stack:[<0>] <frame>",
    // one grep each: a shell loop per thread takes seconds for system_server.
    QHash<int, int> indexByTid;
    for (int i = 0; i < d.threads.size(); ++i)
        indexByTid.insert(d.threads.at(i).tid, i);
    auto threadOf = [&d, &indexByTid](const QString &line, QString &value) -> ThreadSample * {
        const int task = line.indexOf(QLatin1String("/task/"));
        const int colon = line.indexOf(QLatin1Char(':'));
        if (task < 0 || colon < task)
            return nullptr;
        const int tid = line.mid(task + 6).section(QLatin1Char('/'), 0, 0).toInt();
        value = line.mid(colon + 1).trimmed();
        return indexByTid.contains(tid) ? &d.threads[indexByTid.value(tid)] : nullptr;
    };
    for (const QString &line : sections.value(QStringLiteral("WCHAN"))) {
        QString wchan;
        if (ThreadSample *t = threadOf(line, wchan))
            t->wchan = wchan == QLatin1String("0") ? QString() : wchan;
    }
    for (const QString &line : sections.value(QStringLiteral("KSTACK"))) {
        QString frame;
        ThreadSample *t = threadOf(line, frame);
        if (!t)
            continue;
        if (frame.startsWith(QLatin1String("[<")))
            frame = frame.mid(frame.indexOf(QLatin1Char(']')) + 1).trimmed();
        t->kernelStack << frame;
    }

    std::sort(d.threads.begin(), d.threads.end(),
              [](const ThreadSample &a, const ThreadSample &b) { return a.tid < b.tid; });
    for (const ThreadSample &t : std::as_const(d.threads)) {
        if (t.tid == d.request.pid) {
            d.kernelStack = t.kernelStack;
            d.wchan       = t.wchan;
        }
    }
}

// ── RAM ─────────────────────────────────────────────────────────────────────

/** "Pss:   18775 kB" / "MemTotal: 5968696 kB" lines into a name → kB table. */
void readKbTable(const QStringList &lines, QHash<QString, qint64> &out)
{
    static const QRegularExpression entry(QStringLiteral(R"(^(\w+):\s+(\d+)\s*kB)"));
    for (const QString &line : lines) {
        if (const auto m = entry.match(line); m.hasMatch())
            out.insert(m.captured(1), m.captured(2).toLongLong());
    }
}

/**
 * showmap: one row per mapped object — virtual size, RSS, PSS, shared clean,
 * shared dirty, private clean, private dirty, swap, swapPSS, then columns
 * that vary by release, the mapping count and the object's name.
 */
void readShowmap(const QStringList &lines, QVector<MemoryMapping> &out)
{
    static const QRegularExpression number(QStringLiteral(R"(^\d+$)"));
    for (const QString &line : lines) {
        const QStringList tokens = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (tokens.size() < 11 || !number.match(tokens.first()).hasMatch())
            continue;
        int name = 0;
        while (name < tokens.size() && number.match(tokens.at(name)).hasMatch())
            ++name;
        if (name < 10 || name >= tokens.size())
            continue;
        MemoryMapping m;
        m.name = tokens.mid(name).join(QLatin1Char(' '));
        if (m.name == QLatin1String("TOTAL"))
            continue;
        m.rssKb          = tokens.at(1).toLongLong();
        m.pssKb          = tokens.at(2).toLongLong();
        m.privateCleanKb = tokens.at(5).toLongLong();
        m.privateDirtyKb = tokens.at(6).toLongLong();
        m.swapKb         = tokens.at(7).toLongLong();
        m.count          = tokens.at(name - 1).toInt();
        out.append(m);
    }
}

/** Raw /proc/<pid>/smaps, where the device has no showmap: summed by object. */
void readSmaps(const QStringList &lines, QVector<MemoryMapping> &out)
{
    static const QRegularExpression header(QStringLiteral(R"(^[0-9a-f]+-[0-9a-f]+\s)"));
    static const QRegularExpression field(QStringLiteral(R"(^(\w+):\s+(\d+)\s*kB)"));
    QHash<QString, int> byName;
    MemoryMapping *current = nullptr;
    for (const QString &line : lines) {
        if (header.match(line).hasMatch()) {
            const QStringList parts = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            QString name = parts.mid(5).join(QLatin1Char(' '));
            if (name.isEmpty())
                name = QStringLiteral("[anon]");
            if (!byName.contains(name)) {
                byName.insert(name, int(out.size()));
                MemoryMapping m;
                m.name = name;
                out.append(m);
            }
            current = &out[byName.value(name)];
            ++current->count;
            continue;
        }
        const auto m = field.match(line);
        if (!current || !m.hasMatch())
            continue;
        const QString key = m.captured(1);
        const qint64 kb = m.captured(2).toLongLong();
        if (key == QLatin1String("Rss"))                current->rssKb += kb;
        else if (key == QLatin1String("Pss"))           current->pssKb += kb;
        else if (key == QLatin1String("Private_Dirty")) current->privateDirtyKb += kb;
        else if (key == QLatin1String("Private_Clean")) current->privateCleanKb += kb;
        else if (key == QLatin1String("Swap"))          current->swapKb += kb;
    }
}

void parseMemory(const QHash<QString, QStringList> &sections, ProcessDetails &d)
{
    readKbTable(sections.value(QStringLiteral("ROLLUP")), d.rollupKb);
    readKbTable(sections.value(QStringLiteral("SYSMEM")), d.systemKb);
    d.pressure = sections.value(QStringLiteral("PRESSURE"));

    if (sections.contains(QStringLiteral("SHOWMAP"))) {
        d.mappingSource = QStringLiteral("showmap");
        readShowmap(sections.value(QStringLiteral("SHOWMAP")), d.mappings);
    } else if (sections.contains(QStringLiteral("SMAPS"))) {
        d.mappingSource = QStringLiteral("smaps");
        readSmaps(sections.value(QStringLiteral("SMAPS")), d.mappings);
    }
    std::sort(d.mappings.begin(), d.mappings.end(), [](const MemoryMapping &a, const MemoryMapping &b) {
        return a.pssKb != b.pssKb ? a.pssKb > b.pssKb : a.rssKb > b.rssKb;
    });

    // dmabuf_dump: "PROCESS TOTAL  69556 kB  69556 kB", or "dmabuf info not found".
    if (sections.contains(QStringLiteral("DMABUF"))) {
        static const QRegularExpression total(QStringLiteral(R"(PROCESS TOTAL\s+(\d+)\s*kB\s+(\d+)\s*kB)"));
        d.dmabufRssKb = d.dmabufPssKb = 0;
        for (const QString &line : sections.value(QStringLiteral("DMABUF"))) {
            if (const auto m = total.match(line); m.hasMatch()) {
                d.dmabufRssKb = m.captured(1).toLongLong();
                d.dmabufPssKb = m.captured(2).toLongLong();
            }
        }
    }

    // As Android prints it, minus the banner.
    for (const QString &line : sections.value(QStringLiteral("MEMINFO"))) {
        if (line.startsWith(QLatin1String("Applications Memory Usage"))
            || line.startsWith(QLatin1String("Uptime:")))
            continue;
        d.meminfo << line;
    }
}

// ── Crashes ─────────────────────────────────────────────────────────────────

struct LogBlock {
    qint64      epochMs = -1;
    QStringList msgs;
};

void parseCrashBuffer(const QStringList &lines, ProcessDetails &d)
{
    static const QRegularExpression logLine(QStringLiteral(
        R"(^\s*(\d+)\.(\d+)\s+(\d+)\s+\d+\s+[VDIWEAF]\s+(.*?)\s*: ?(.*)$)"));
    static const QRegularExpression javaProcess(QStringLiteral(R"(^Process: (.+?), PID: (\d+))"));
    static const QRegularExpression fatal(QStringLiteral(
        R"(Fatal signal \d+ \((\w+)\).*?(?: in tid (\d+) \(.*\))?, pid (\d+) \((.*)\)\s*$)"));

    QVector<LogBlock> java, native;
    QHash<int, int> openJava, openNative;   // logging pid → block
    struct Fatal { qint64 epochMs; int pid; int tid; QString text; QString name; };
    QVector<Fatal> fatals;

    for (const QString &text : lines) {
        const QRegularExpressionMatch m = logLine.match(text);
        if (!m.hasMatch())
            continue;
        const qint64 epochMs = m.captured(1).toLongLong() * 1000
                             + (m.captured(2) + QLatin1String("000")).left(3).toLongLong();
        const int     pid = m.captured(3).toInt();
        const QString tag = m.captured(4);
        const QString msg = m.captured(5);

        if (tag == QLatin1String("AndroidRuntime")) {
            if (msg.startsWith(QLatin1String("FATAL EXCEPTION"))) {
                openJava.insert(pid, int(java.size()));
                java.append(LogBlock{epochMs, {msg}});
            } else if (openJava.contains(pid)) {
                java[openJava.value(pid)].msgs << msg;
            }
        } else if (tag == QLatin1String("DEBUG")) {
            if (msg.startsWith(QLatin1String("*** ***"))) {
                openNative.insert(pid, int(native.size()));
                native.append(LogBlock{epochMs, {}});
            } else if (openNative.contains(pid)) {
                native[openNative.value(pid)].msgs << msg;
            }
        } else if (tag == QLatin1String("libc") && msg.contains(QLatin1String("Fatal signal"))) {
            Fatal f{epochMs, pid, 0, msg.trimmed(), QString()};
            if (const auto fm = fatal.match(msg); fm.hasMatch()) {
                f.tid  = fm.captured(2).toInt();
                f.pid  = fm.captured(3).toInt();
                f.name = fm.captured(4);
            }
            fatals.append(f);
        }
    }

    const ProcessDetailsRequest &request = d.request;
    for (const LogBlock &block : std::as_const(java)) {
        CrashReport r;
        r.kind    = Kind::Java;
        r.origin  = Origin::CrashBuffer;
        r.epochMs = block.epochMs;
        QString process;
        bool afterProcess = false;
        for (int i = 1; i < block.msgs.size(); ++i) {
            const QString &msg = block.msgs.at(i);
            if (!afterProcess) {
                if (const auto p = javaProcess.match(msg); p.hasMatch()) {
                    process = p.captured(1);
                    r.pid   = p.captured(2).toInt();
                    afterProcess = true;
                }
                continue;
            }
            if (r.title.isEmpty()) {
                r.title = msg.trimmed();
                continue;
            }
            QString line = msg;
            if (line.startsWith(QLatin1Char('\t')))
                line = QStringLiteral("    ") + line.mid(1);
            r.lines << line;
        }
        if (!request.pids.contains(r.pid) && process != request.name)
            continue;
        if (r.title.isEmpty())
            r.title = block.msgs.value(0);
        r.signature = stackSignature(QStringLiteral("java"),
                                     r.title.section(QLatin1Char(':'), 0, 0), r.lines);
        d.crashes.append(r);
    }

    QSet<int> nativePids;
    for (const LogBlock &block : std::as_const(native)) {
        CrashReport r;
        r.kind    = Kind::Native;
        r.origin  = Origin::CrashBuffer;
        r.epochMs = block.epochMs;
        QString command;
        readNativeLines(block.msgs, r, command);
        if (!request.pids.contains(r.pid) && !commandMatches(command, request))
            continue;
        nativePids.insert(r.pid);
        d.crashes.append(r);
    }
    // crash_dump could not write a tombstone: libc's line is all there is.
    for (const Fatal &f : std::as_const(fatals)) {
        if (nativePids.contains(f.pid) || !request.pids.contains(f.pid))
            continue;
        CrashReport r;
        r.kind      = Kind::Native;
        r.origin    = Origin::CrashBuffer;
        r.epochMs   = f.epochMs;
        r.pid       = f.pid;
        r.tid       = f.tid;
        r.title     = f.text;
        r.signature = QStringLiteral("native|") + signalOf(f.text);
        nativePids.insert(f.pid);
        d.crashes.append(r);
    }
}

void parseTombstones(const QHash<QString, QStringList> &sections, ProcessDetails &d)
{
    static const QRegularExpression timestamp(QStringLiteral(R"(^Timestamp: (.*)$)"));
    for (auto it = sections.cbegin(); it != sections.cend(); ++it) {
        if (!it.key().startsWith(QLatin1String("TOMBSTONE ")))
            continue;
        const QStringList head = it.key().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        CrashReport r;
        r.kind   = Kind::Native;
        r.origin = Origin::Tombstone;
        r.file   = head.value(2);
        for (const QString &line : it.value()) {
            if (const auto m = timestamp.match(line); m.hasMatch()) {
                r.epochMs = deviceTimeToEpochMs(m.captured(1), d.utcOffsetMinutes);
                break;
            }
        }
        if (r.epochMs < 0)
            r.epochMs = head.value(1).toLongLong() * 1000;
        QString command;
        readNativeLines(it.value(), r, command);
        r.earlierBoot = d.bootEpochMs > 0 && r.epochMs > 0 && r.epochMs < d.bootEpochMs;

        // The crash buffer may hold the same crash: name the file there instead.
        bool merged = false;
        for (CrashReport &other : d.crashes) {
            if (other.origin == Origin::CrashBuffer && other.kind == Kind::Native
                && other.pid == r.pid && (r.tid == 0 || other.tid == 0 || other.tid == r.tid)
                && qAbs(other.epochMs - r.epochMs) < kSameCrashMs && other.file.isEmpty()) {
                other.file = r.file;
                merged = true;
                break;
            }
        }
        if (!merged)
            d.crashes.append(r);
    }
}

void parseAnrs(const QHash<QString, QStringList> &sections, ProcessDetails &d)
{
    static const QRegularExpression sysTid(QStringLiteral(R"(sysTid=(\d+))"));
    for (auto it = sections.cbegin(); it != sections.cend(); ++it) {
        if (!it.key().startsWith(QLatin1String("ANR ")))
            continue;
        const QStringList head = it.key().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        CrashReport r;
        r.kind   = Kind::Anr;
        r.origin = Origin::AnrTrace;
        r.file   = head.value(2);
        // anr_2026-11-20-20-40-52-690: when the ANR was dumped, device local time.
        r.epochMs = deviceTimeToEpochMs(r.file.section(QLatin1Char('/'), -1).mid(4), d.utcOffsetMinutes);
        if (r.epochMs < 0)
            r.epochMs = head.value(1).toLongLong() * 1000;
        // The main thread's stack; when ART could not dump it, only where
        // each thread waited in the kernel ("sysTid=N  wchan").
        QStringList main, waiting;
        QString failure;
        for (const QString &line : it.value()) {
            if (r.title.isEmpty() && line.startsWith(QLatin1String("Subject:"))) {
                r.title = line.mid(8).trimmed();
                continue;
            }
            if (r.pid == 0) {
                if (const auto m = sysTid.match(line); m.hasMatch())
                    r.pid = m.captured(1).toInt();
            }
            if (line.startsWith(QLatin1String("libdebuggerd_client:")))
                failure = line.trimmed();
            else if (line.startsWith(QLatin1String("sysTid=")))
                waiting << QStringLiteral("  ") + line.simplified();
            else
                main << line;
        }
        if (!main.isEmpty()) {
            r.lines = main;
        } else if (!waiting.isEmpty()) {
            r.lines << QObject::tr("No stack in the trace — the dump failed%1. Where its threads waited:")
                           .arg(failure.isEmpty() ? QString() : QStringLiteral(" (") + failure + QLatin1Char(')'))
                    << waiting;
        }
        if (r.title.isEmpty())
            r.title = QObject::tr("ANR");
        r.earlierBoot = d.bootEpochMs > 0 && r.epochMs > 0 && r.epochMs < d.bootEpochMs;
        r.signature = stackSignature(QStringLiteral("anr"), QString(), r.lines);
        d.crashes.append(r);
    }
}

void parseExits(const QStringList &lines, ProcessDetails &d)
{
    static const QRegularExpression stamp(QStringLiteral(
        R"(timestamp=(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d(?:\.\d+)?)\s+pid=(\d+))"));
    static const QRegularExpression reason(QStringLiteral(
        R"(reason=(\d+) \((.*?)\) subreason=(\d+) \((.*?)\) status=(-?\d+))"));
    static const QRegularExpression importance(QStringLiteral(R"(importance=(\d+))"));
    static const QRegularExpression rss(QStringLiteral(R"(\brss=(\S+))"));
    static const QRegularExpression description(QStringLiteral(R"(description=(.*?)\s+state=)"));

    QSet<QString> seen;
    ExitRecord *current = nullptr;
    for (const QString &line : lines) {
        if (const auto m = stamp.match(line); m.hasMatch()) {
            ExitRecord e;
            e.time    = m.captured(1);
            e.pid     = m.captured(2).toInt();
            e.epochMs = deviceTimeToEpochMs(e.time, d.utcOffsetMinutes);
            e.earlierBoot = d.bootEpochMs > 0 && e.epochMs > 0 && e.epochMs < d.bootEpochMs;
            const QString id = e.time + QLatin1Char('/') + QString::number(e.pid);
            if (seen.contains(id)) {
                current = nullptr;
                continue;
            }
            seen.insert(id);
            d.exits.append(e);
            current = &d.exits.last();
            continue;
        }
        if (!current)
            continue;
        if (const auto m = reason.match(line); m.hasMatch()) {
            current->reasonCode = m.captured(1).toInt();
            current->reason     = m.captured(2);
            current->subreason  = m.captured(4) == QLatin1String("UNKNOWN") ? QString() : m.captured(4);
            current->status     = m.captured(5).toInt();
        }
        if (const auto m = importance.match(line); m.hasMatch())
            current->importance = m.captured(1).toInt();
        if (const auto m = rss.match(line); m.hasMatch())
            current->rss = m.captured(1);
        if (const auto m = description.match(line); m.hasMatch()) {
            const QString text = m.captured(1).trimmed();
            current->description = text == QLatin1String("null") ? QString() : text;
        }
    }
    std::stable_sort(d.exits.begin(), d.exits.end(), [](const ExitRecord &a, const ExitRecord &b) {
        return a.epochMs > b.epochMs;
    });
}

// ── SELinux ─────────────────────────────────────────────────────────────────

void parseDenials(const QStringList &lines, bool kernel, QHash<quint64, int> &bySerial,
                  ProcessDetails &d)
{
    static const QRegularExpression kernelTime(QStringLiteral(R"(^\[\s*(\d+)\.(\d+)\])"));
    static const QRegularExpression logLine(QStringLiteral(
        R"(^\s*(\d+)\.(\d+)\s+(\d+)\s+\d+\s+[VDIWEAF]\s)"));
    static const QRegularExpression serial(QStringLiteral(R"(audit\((\d+)\.(\d+):(\d+)\))"));
    static const QRegularExpression perms(QStringLiteral(R"(avc:\s+denied\s+\{\s*([^}]*?)\s*\})"));
    static const QRegularExpression pid(QStringLiteral(R"(\bpid=(\d+))"));
    static const QRegularExpression comm(QStringLiteral(R"RE(\bcomm=(?:"([^"]*)"|(\S+)))RE"));
    static const QRegularExpression scontext(QStringLiteral(R"(\bscontext=([^\s']+))"));
    static const QRegularExpression tcontext(QStringLiteral(R"(\btcontext=([^\s']+))"));
    static const QRegularExpression tclass(QStringLiteral(R"(\btclass=([^\s']+))"));
    static const QRegularExpression permissive(QStringLiteral(R"(\bpermissive=(\d))"));
    static const QRegularExpression target(QStringLiteral(R"(\}\s+for\s+(.*?)\s*scontext=)"));
    static const QRegularExpression noise(QStringLiteral(
        R"((?:^|\s)(?:pid|uid|gid|sid|comm|sauid|ssid)=(?:"[^"]*"|\S+))"));

    for (const QString &line : lines) {
        const int avc = line.indexOf(QLatin1String("avc:"));
        if (avc < 0)
            continue;
        const QString message = line.mid(avc);
        SelinuxDenial x;
        x.raw = line.trimmed();

        if (kernel) {
            if (const auto m = kernelTime.match(line); m.hasMatch())
                x.bootMs = m.captured(1).toLongLong() * 1000
                         + (m.captured(2) + QLatin1String("000")).left(3).toLongLong();
        } else if (const auto m = logLine.match(line); m.hasMatch()) {
            x.epochMs = m.captured(1).toLongLong() * 1000
                      + (m.captured(2) + QLatin1String("000")).left(3).toLongLong();
            x.pid = m.captured(3).toInt();   // logd puts the denied pid here
        }
        if (const auto m = serial.match(line); m.hasMatch()) {
            x.serial = m.captured(3).toULongLong();
            // logd's copy in the kernel log keeps the real time of the denial.
            if (x.epochMs < 0 && m.captured(1).toLongLong() > 1000000000LL)
                x.epochMs = m.captured(1).toLongLong() * 1000
                          + (m.captured(2) + QLatin1String("000")).left(3).toLongLong();
        }
        if (const auto m = pid.match(message); m.hasMatch())
            x.pid = m.captured(1).toInt();
        if (const auto m = comm.match(message); m.hasMatch())
            x.comm = m.captured(1).isEmpty() ? m.captured(2) : m.captured(1);
        if (const auto m = perms.match(message); m.hasMatch())
            x.perms = m.captured(1).simplified();
        if (const auto m = scontext.match(message); m.hasMatch())
            x.scontext = m.captured(1);
        if (const auto m = tcontext.match(message); m.hasMatch())
            x.tcontext = m.captured(1);
        if (const auto m = tclass.match(message); m.hasMatch())
            x.tclass = m.captured(1);
        if (const auto m = permissive.match(message); m.hasMatch())
            x.permissive = m.captured(1) == QLatin1String("1");
        if (const auto m = target.match(message); m.hasMatch()) {
            QString what = m.captured(1);
            what.replace(noise, QString());
            x.target = what.simplified();
        }
        if (x.perms.isEmpty())
            continue;

        if (x.serial > 0) {
            const auto it = bySerial.constFind(x.serial);
            if (it != bySerial.cend()) {
                // logd's kernel-log copy drops the pid; its logcat copy has it.
                SelinuxDenial &first = d.denials[*it];
                if (first.pid == 0)
                    first.pid = x.pid;
                if (first.epochMs < 0)
                    first.epochMs = x.epochMs;
                if (first.bootMs < 0)
                    first.bootMs = x.bootMs;
                if (first.comm.isEmpty())
                    first.comm = x.comm;
                continue;
            }
            bySerial.insert(x.serial, int(d.denials.size()));
        }
        d.denials.append(x);
    }
}

/** Keep the denials that are about the requested process. */
void attributeDenials(ProcessDetails &d)
{
    const ProcessDetailsRequest &request = d.request;
    QSet<int> ids = request.pids;
    if (request.pid > 0)
        ids.insert(request.pid);
    QSet<QString> comms(request.comms.cbegin(), request.comms.cend());
    if (request.name.size() <= 15)
        comms.insert(request.name);
    for (const ThreadSample &t : std::as_const(d.threads)) {
        ids.insert(t.tid);
        comms.insert(t.name);
    }

    auto belongs = [&](const SelinuxDenial &x) {
        const bool known = !request.label.isEmpty();
        const bool sameContext = known && x.scontext == request.label;
        if (known && !x.scontext.isEmpty() && !sameContext)
            return false;   // another domain: a reused pid, not this process
        if (x.pid > 0 && ids.contains(x.pid))
            return true;
        if (sameContext && !request.labelShared)
            return true;
        return !x.comm.isEmpty() && comms.contains(x.comm) && (sameContext || !known);
    };

    QVector<SelinuxDenial> kept;
    for (const SelinuxDenial &x : std::as_const(d.denials)) {
        if (belongs(x))
            kept.append(x);
    }
    auto when = [&d](const SelinuxDenial &x) {
        if (x.epochMs >= 0)
            return x.epochMs;
        return d.bootEpochMs >= 0 && x.bootMs >= 0 ? d.bootEpochMs + x.bootMs : x.bootMs;
    };
    std::stable_sort(kept.begin(), kept.end(), [&when](const SelinuxDenial &a, const SelinuxDenial &b) {
        return when(a) < when(b);
    });
    d.denials = kept;
}

} // namespace

namespace ProcessDetailsParser {

ProcessDetails parse(const QString &output, const ProcessDetailsRequest &request)
{
    ProcessDetails d;
    d.request = request;
    const QHash<QString, QStringList> sections = ProcessSnapshotParser::sections(output);

    ProcessSnapshot clock;
    ProcessSnapshotParser::parseClock(sections.value(QStringLiteral("CLOCK")), clock);
    d.uptimeMs         = clock.uptimeMs;
    d.bootEpochMs      = clock.bootEpochMs;
    d.utcOffsetMinutes = clock.utcOffsetMinutes;
    d.selinuxMode      = sections.value(QStringLiteral("SELINUX")).value(0).trimmed();

    parseRuntime(sections, d);
    parseMemory(sections, d);

    parseCrashBuffer(sections.value(QStringLiteral("CRASH")), d);
    parseTombstones(sections, d);
    parseAnrs(sections, d);
    std::stable_sort(d.crashes.begin(), d.crashes.end(), [](const CrashReport &a, const CrashReport &b) {
        return a.epochMs < b.epochMs;
    });
    d.exitsRead = sections.contains(QStringLiteral("EXITS"));
    parseExits(sections.value(QStringLiteral("EXITS")), d);

    QHash<quint64, int> bySerial;
    parseDenials(sections.value(QStringLiteral("AVCK")), true, bySerial, d);
    parseDenials(sections.value(QStringLiteral("AVCE")), false, bySerial, d);
    attributeDenials(d);

    if (!sections.contains(QStringLiteral("END")) && !sections.contains(QStringLiteral("CLOCK")))
        d.error = QObject::tr("The device did not answer");
    return d;
}

QStringList capabilityNames(const QString &hexMask)
{
    static const char *const kNames[] = {
        "CHOWN", "DAC_OVERRIDE", "DAC_READ_SEARCH", "FOWNER", "FSETID", "KILL", "SETGID",
        "SETUID", "SETPCAP", "LINUX_IMMUTABLE", "NET_BIND_SERVICE", "NET_BROADCAST",
        "NET_ADMIN", "NET_RAW", "IPC_LOCK", "IPC_OWNER", "SYS_MODULE", "SYS_RAWIO",
        "SYS_CHROOT", "SYS_PTRACE", "SYS_PACCT", "SYS_ADMIN", "SYS_BOOT", "SYS_NICE",
        "SYS_RESOURCE", "SYS_TIME", "SYS_TTY_CONFIG", "MKNOD", "LEASE", "AUDIT_WRITE",
        "AUDIT_CONTROL", "SETFCAP", "MAC_OVERRIDE", "MAC_ADMIN", "SYSLOG", "WAKE_ALARM",
        "BLOCK_SUSPEND", "AUDIT_READ", "PERFMON", "BPF", "CHECKPOINT_RESTORE",
    };
    constexpr int kCount = int(sizeof(kNames) / sizeof(kNames[0]));
    bool ok = false;
    const quint64 mask = hexMask.trimmed().toULongLong(&ok, 16);
    QStringList names;
    if (!ok)
        return names;
    for (int bit = 0; bit < 64; ++bit) {
        if (mask & (quint64(1) << bit))
            names << (bit < kCount ? QStringLiteral("CAP_") + QLatin1String(kNames[bit])
                                   : QStringLiteral("cap%1").arg(bit));
    }
    return names;
}

QString schedulingPolicyName(int policy)
{
    switch (policy) {
    case 0: return QStringLiteral("SCHED_OTHER");
    case 1: return QStringLiteral("SCHED_FIFO");
    case 2: return QStringLiteral("SCHED_RR");
    case 3: return QStringLiteral("SCHED_BATCH");
    case 5: return QStringLiteral("SCHED_IDLE");
    case 6: return QStringLiteral("SCHED_DEADLINE");
    default: return QStringLiteral("policy %1").arg(policy);
    }
}

QString shortFrame(const QString &frame)
{
    static const QRegularExpression buildId(QStringLiteral(R"(\s*\(BuildId: [0-9a-f]+\))"));
    QString text = frame;
    text.replace(buildId, QString());
    return text.trimmed();
}

} // namespace ProcessDetailsParser
