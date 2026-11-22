#include "processtreebuilder.h"

#include "processsnapshotparser.h"

#include <algorithm>

namespace {

using Kind   = ProcessEvent::Kind;
using Source = ProcessEvent::Source;

/** The kernel keeps 15 characters of a thread name. */
constexpr int kCommLength = 15;
/** Without init.svc_debug_pid.*, a child of init started this close to a service's start is it. */
constexpr qint64 kServiceStartMatchMs = 50;
/** An event this long before a process started cannot be about that process. */
constexpr qint64 kPidReuseSlackMs = 1000;

/** "/vendor/bin/hw/foo --flag" → "foo". */
QString baseName(const QString &command)
{
    const QString first = command.section(QLatin1Char(' '), 0, 0, QString::SectionSkipEmpty);
    const int slash = first.lastIndexOf(QLatin1Char('/'));
    return slash >= 0 ? first.mid(slash + 1) : first;
}

/**
 * True when @p shortName is @p name cut to a thread name: the kernel keeps
 * the first 15 characters, Android keeps the last 15 of an app's name.
 */
bool commMatches(const QString &shortName, const QString &name)
{
    if (shortName.size() != kCommLength || name.size() <= kCommLength)
        return false;
    return name.startsWith(shortName) || name.endsWith(shortName);
}

bool namesMatch(const ProcessNode &node, const QString &process)
{
    if (process.isEmpty())
        return true;
    const QString base = baseName(process);
    return node.info.name == process || node.info.name == base
        || (!node.info.args.isEmpty() && baseName(node.info.args) == base)
        || commMatches(process, node.info.name);
}

/** The key a process keeps across refreshes, or "" when it is not worth tracking. */
QString trackKey(const ProcessNode &node, const QHash<QString, int> &nameCount,
                 const QString &parentName)
{
    if (!node.service.isEmpty())
        return QStringLiteral("svc:") + node.service;
    if (node.info.kernelThread || node.info.name.isEmpty())
        return QString();
    if (node.notRunning)
        return QStringLiteral("proc:") + node.info.name;
    // Only one process of that name, so a new pid means it came back. Daemons
    // under init and apps under a zygote are long-lived; anything else (shells,
    // one-off tools) starting again is not a restart.
    if (nameCount.value(node.info.name) != 1)
        return QString();
    if (node.info.ppid == 1 || parentName.contains(QLatin1String("zygote")))
        return QStringLiteral("proc:") + node.info.name;
    return QString();
}

/** Fold the events into counts and decide whether the node needs attention. */
void summarise(ProcessNode &node, const ProcessSnapshot &snapshot, const QSet<int> &trackedPids)
{
    std::stable_sort(node.events.begin(), node.events.end(),
                     [](const ProcessEvent &a, const ProcessEvent &b) { return a.bootMs < b.bootMs; });

    node.pidsSeen = trackedPids;
    if (!node.notRunning && node.info.pid > 0)
        node.pidsSeen.insert(node.info.pid);

    QSet<int> stopRequested;
    for (const ProcessEvent &e : std::as_const(node.events)) {
        if (e.kind == Kind::StopRequested)
            stopRequested.insert(e.pid);
    }

    QSet<int> crashed, failed;
    QSet<QString> anrs;
    int dmesgStarts = 0;
    int unknownPid  = 0;
    for (const ProcessEvent &e : std::as_const(node.events)) {
        if (e.pid > 0)
            node.pidsSeen.insert(e.pid);
        const int instance = e.pid > 0 ? e.pid : -(++unknownPid);
        switch (e.kind) {
        case Kind::JavaCrash:
        case Kind::NativeCrash:
            crashed.insert(instance);
            break;
        case Kind::Signaled:
            if (ProcessSnapshotParser::isCrashSignal(e.code))
                crashed.insert(instance);
            else if (e.code == 9 && !stopRequested.contains(e.pid))
                failed.insert(instance);   // killed, and not by init
            break;
        case Kind::Exited:
            if (e.code != 0)
                failed.insert(instance);
            break;
        case Kind::Anr:
            anrs.insert(QStringLiteral("%1@%2").arg(e.pid).arg(e.bootMs / 1000));
            break;
        case Kind::Started:
            if (e.source == Source::Dmesg)
                ++dmesgStarts;
            break;
        case Kind::CrashLoop:
            node.crashLoop = true;
            break;
        default:
            break;
        }
    }
    node.crashes  = crashed.size();
    node.failures = failed.size();
    node.anrs     = anrs.size();

    // Every new pid is a restart. init's start lines say the same where the
    // kernel log still reaches back: all of them are restarts when the first
    // start has already scrolled out of it.
    const int fromPids = qMax(0, int(node.pidsSeen.size()) - 1);
    int fromStarts = 0;
    if (dmesgStarts > 0) {
        const bool firstStartInLog = node.firstStartMs < 0
                                  || node.firstStartMs >= snapshot.dmesgFromMs;
        fromStarts = firstStartInLog ? dmesgStarts - 1 : dmesgStarts;
    }
    const int counted = qMax(fromPids, fromStarts);
    // init stamps ro.boottime.<service> once, at the first start: a running
    // process younger than that is a later instance.
    const bool evidence = !node.service.isEmpty() && !node.notRunning
                       && node.firstStartMs >= 0 && node.info.startMs >= 0
                       && node.info.startMs - node.firstStartMs
                              > ProcessTreeBuilder::kRestartEvidenceMs;
    node.restarts        = qMax(counted, evidence ? 1 : 0);
    node.restartsAtLeast = evidence && counted == 0;

    node.issue = node.crashes > 0 || node.anrs > 0 || node.failures > 0 || node.crashLoop
              || node.serviceState == QLatin1String("restarting")
              || (!node.service.isEmpty() && node.restarts > 0)
              || node.restarts >= ProcessTreeBuilder::kAppRestartIssueThreshold;
}

} // namespace

namespace ProcessTreeBuilder {

QVector<ProcessNode> build(const ProcessSnapshot &snapshot, ProcessHistory &history)
{
    if (history.serial != snapshot.serial || history.bootId != snapshot.bootId)
        history.reset(snapshot.serial, snapshot.bootId);

    // ── Running processes ───────────────────────────────────────────────────
    const QSet<int> probe(snapshot.probePids.cbegin(), snapshot.probePids.cend());
    QVector<ProcessNode> nodes;
    nodes.reserve(snapshot.processes.size());
    QHash<int, int> nodeByPid;
    QHash<QString, int> nameCount;
    for (const ProcessInfo &p : snapshot.processes) {
        if (probe.contains(p.pid))
            continue;
        ProcessNode node;
        node.info = p;
        nodeByPid.insert(p.pid, nodes.size());
        if (!p.kernelThread)
            nameCount[p.name] += 1;
        nodes.append(node);
    }
    for (ProcessNode &node : nodes)
        node.uniqueName = !node.info.kernelThread && nameCount.value(node.info.name) == 1;

    // ── init services → their process ───────────────────────────────────────
    QHash<QString, int> nodeByService;
    bool debugPids = false;
    for (const ServiceInfo &s : snapshot.services) {
        if (s.pid <= 0)
            continue;
        debugPids = true;
        const int index = nodeByPid.value(s.pid, -1);
        if (index >= 0)
            nodeByService.insert(s.name, index);
    }
    if (!debugPids) {
        // No init.svc_debug_pid.*: a child of init that started together with
        // the service is that service.
        for (const ServiceInfo &s : snapshot.services) {
            if (s.state != QLatin1String("running") || s.firstStartMs < 0)
                continue;
            for (int i = 0; i < nodes.size(); ++i) {
                const ProcessInfo &p = nodes.at(i).info;
                if (p.ppid == 1 && p.startMs >= 0
                    && qAbs(p.startMs - s.firstStartMs) <= kServiceStartMatchMs
                    && !nodeByService.values().contains(i)) {
                    nodeByService.insert(s.name, i);
                    break;
                }
            }
        }
    }
    for (auto it = nodeByService.cbegin(); it != nodeByService.cend(); ++it) {
        ProcessNode &node = nodes[it.value()];
        const ServiceInfo service = snapshot.services.value(it.key());
        node.service      = service.name;
        node.serviceState = service.state;
        node.firstStartMs = service.firstStartMs;
    }

    // ── What changed since the last refresh ─────────────────────────────────
    QVector<QString> keys(nodes.size());
    for (int i = 0; i < nodes.size(); ++i) {
        const ProcessNode &node = nodes.at(i);
        const int parent = nodeByPid.value(node.info.ppid, -1);
        keys[i] = trackKey(node, nameCount, parent >= 0 ? nodes.at(parent).info.name : QString());
        if (keys.at(i).isEmpty())
            continue;
        auto last = history.lastPid.constFind(keys.at(i));
        if (last != history.lastPid.cend() && last.value() != node.info.pid) {
            ProcessEvent e;
            e.kind    = Kind::Restarted;
            e.source  = Source::Observed;
            e.bootMs  = node.info.startMs;
            e.pid     = node.info.pid;
            e.process = node.info.name;
            e.service = node.service;
            e.detail  = QStringLiteral("pid %1 → %2").arg(last.value()).arg(node.info.pid);
            history.observed.append(e);
        }
        history.lastPid.insert(keys.at(i), node.info.pid);
        history.pidsSeen[keys.at(i)].insert(node.info.pid);
    }

    // ── Events → the process they are about ─────────────────────────────────
    QHash<QString, int> nodeByName;
    for (int i = 0; i < nodes.size(); ++i) {
        const ProcessInfo &p = nodes.at(i).info;
        if (!p.kernelThread && nameCount.value(p.name) == 1)
            nodeByName.insert(p.name, i);
    }
    QHash<int, QString> serviceByPid;
    for (const ProcessEvent &e : snapshot.events) {
        if (e.pid > 0 && !e.service.isEmpty())
            serviceByPid.insert(e.pid, e.service);
    }

    QHash<QString, int> goneByKey;
    auto notRunningNode = [&](const QString &service, const QString &process) {
        const QString key = service.isEmpty() ? QStringLiteral("proc:") + process
                                              : QStringLiteral("svc:") + service;
        if (const auto it = goneByKey.constFind(key); it != goneByKey.cend())
            return it.value();
        ProcessNode node;
        node.notRunning = true;
        node.service    = service;
        node.info.name  = service.isEmpty() ? process : service;
        if (!service.isEmpty()) {
            const ServiceInfo info = snapshot.services.value(service);
            node.serviceState = info.state;
            node.firstStartMs = info.firstStartMs;
        }
        goneByKey.insert(key, nodes.size());
        nodes.append(node);
        keys.append(key);
        return int(nodes.size() - 1);
    };
    auto byName = [&](const QString &process) {
        if (process.isEmpty())
            return -1;
        int index = nodeByName.value(process, -1);
        if (index < 0)
            index = nodeByName.value(baseName(process), -1);
        if (index >= 0)
            return index;
        int found = -1;
        for (int i = 0; i < nodes.size(); ++i) {
            const ProcessNode &node = nodes.at(i);
            if (node.notRunning || node.info.kernelThread || !commMatches(process, node.info.name))
                continue;
            if (found >= 0)
                return -1;   // ambiguous
            found = i;
        }
        return found;
    };

    QVector<ProcessEvent> events = snapshot.events;
    events += history.observed;
    for (const ProcessEvent &e : std::as_const(events)) {
        QString service = e.service;
        if (service.isEmpty() && e.pid > 0)
            service = serviceByPid.value(e.pid);

        int target = -1;
        if (!service.isEmpty()) {
            target = nodeByService.value(service, -1);
            if (target < 0)
                target = notRunningNode(service, QString());
        } else {
            if (e.pid > 0) {
                const int index = nodeByPid.value(e.pid, -1);
                // A pid the kernel has since handed to a newer process is not this one.
                if (index >= 0 && namesMatch(nodes.at(index), e.process)
                    && (e.bootMs < 0 || nodes.at(index).info.startMs < 0
                        || nodes.at(index).info.startMs <= e.bootMs + kPidReuseSlackMs))
                    target = index;
            }
            if (target < 0)
                target = byName(e.process);
            if (target < 0 && !e.process.isEmpty())
                target = notRunningNode(QString(), e.process);
        }
        if (target >= 0)
            nodes[target].events.append(e);
    }

    // ── Counts, and only the gone processes worth showing ───────────────────
    QVector<ProcessNode> result;
    result.reserve(nodes.size());
    for (int i = 0; i < nodes.size(); ++i) {
        ProcessNode &node = nodes[i];
        summarise(node, snapshot, history.pidsSeen.value(keys.at(i)));
        if (node.notRunning) {
            if (!node.issue)
                continue;
            // Name the last instance, so the row says which pid to look for.
            for (const ProcessEvent &e : std::as_const(node.events)) {
                if (e.pid > 0)
                    node.info.pid = e.pid;
            }
        }
        result.append(std::move(node));
    }
    return result;
}

} // namespace ProcessTreeBuilder
