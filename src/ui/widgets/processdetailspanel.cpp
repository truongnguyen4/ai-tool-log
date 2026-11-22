#include "processdetailspanel.h"

#include "colorscheme.h"
#include "components.h"
#include "processdetailsparser.h"
#include "processtreemodel.h"

#include <QDateTime>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QMap>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QTime>
#include <QTimeZone>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace {

using Kind = CrashReport::Kind;

constexpr int kMaxStackLines  = 30;
constexpr int kMaxExitRecords = 12;
constexpr int kMaxRawDenials  = 30;
constexpr int kMaxPidsListed  = 8;
constexpr int kMaxBusyThreads = 3;
constexpr int kLabelWidth     = 13;
constexpr int kMaxMappings    = 25;
/** Readings kept per process for the memory trend. */
constexpr int kMaxMemorySamples = 50;
/** Kernel threads and processes: a sample of 0.5 s resolves 2 % of one core. */
constexpr double kBusyThreshold = 0.5;

const char kTabKey[]      = "processes/detailsTab";
const char kThreadSplit[] = "processes/threadSplitter";

enum ThreadColumn {
    TidColumn, NameColumn, StateColumn, CpuNowColumn, CpuTimeColumn,
    PriorityColumn, NiceColumn, PolicyColumn, CoreColumn, WaitColumn, ThreadColumnCount
};

/** Sorts numeric columns by number (Qt::UserRole), the rest by text. */
class ThreadItem : public QTreeWidgetItem
{
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem &other) const override
    {
        const int column = treeWidget() ? treeWidget()->sortColumn() : 0;
        const QVariant a = data(column, Qt::UserRole);
        const QVariant b = other.data(column, Qt::UserRole);
        if (a.isValid() && b.isValid())
            return a.toDouble() < b.toDouble();
        return text(column) < other.text(column);
    }
};

QString row(const QString &label, const QString &value)
{
    return label.leftJustified(kLabelWidth) + QLatin1String("  ") + value;
}

QString number(qint64 value)
{
    static const QLocale english(QLocale::English);
    return english.toString(value);
}

/** "39664 kB" → "38.7 MB". */
QString memory(const QString &statusValue)
{
    const qint64 kb = statusValue.section(QLatin1Char(' '), 0, 0).toLongLong();
    if (statusValue.isEmpty())
        return QString();
    if (kb >= 1024 * 1024)
        return QStringLiteral("%1 GB").arg(kb / (1024.0 * 1024.0), 0, 'f', 2);
    if (kb >= 1024)
        return QStringLiteral("%1 MB").arg(kb / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 kB").arg(kb);
}

/** 18775 → "18.3 MB". */
QString kb(qint64 value)
{
    if (value < 0)
        return QObject::tr("—");
    if (value >= 1024 * 1024)
        return QStringLiteral("%1 GB").arg(value / (1024.0 * 1024.0), 0, 'f', 2);
    if (value >= 1024)
        return QStringLiteral("%1 MB").arg(value / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 kB").arg(value);
}

/** "+1.2 MB", "-0.4 MB", "±0". */
QString kbDelta(qint64 value)
{
    if (value == 0)
        return QStringLiteral("±0");
    return (value > 0 ? QStringLiteral("+") : QStringLiteral("-")) + kb(qAbs(value));
}

/** "1d 02:13:05", "4:05:12", "12 s". */
QString duration(qint64 ms)
{
    if (ms < 0)
        return QString();
    const qint64 s = ms / 1000;
    if (s < 60)
        return QStringLiteral("%1 s").arg(s);
    const qint64 d = s / 86400, h = (s % 86400) / 3600, m = (s % 3600) / 60, sec = s % 60;
    const QString hms = QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QLatin1Char('0'))
                                                .arg(sec, 2, 10, QLatin1Char('0'));
    return d > 0 ? QStringLiteral("%1d %2").arg(d).arg(hms) : hms;
}

QString percent(double value)
{
    return value < 0 ? QObject::tr("—") : QStringLiteral("%1 %").arg(value, 0, 'f', 1);
}

QString stateName(QChar state)
{
    switch (state.toLatin1()) {
    case 'R': return QObject::tr("running");
    case 'S': return QObject::tr("sleeping");
    case 'D': return QObject::tr("uninterruptible sleep — waiting in a driver / I/O");
    case 'T': return QObject::tr("stopped");
    case 't': return QObject::tr("stopped by a debugger");
    case 'Z': return QObject::tr("zombie — exited, its parent has not reaped it");
    case 'X': return QObject::tr("dead");
    case 'I': return QObject::tr("idle");
    default:  return QString();
    }
}

/** What lmkd and ActivityManager make of an oom_score_adj. */
QString oomMeaning(int adj)
{
    if (adj <= -1000) return QObject::tr("never killed by lmkd");
    if (adj < 0)      return QObject::tr("system / persistent — killed last");
    if (adj < 100)    return QObject::tr("foreground");
    if (adj < 200)    return QObject::tr("visible");
    if (adj < 300)    return QObject::tr("perceptible");
    if (adj < 600)    return QObject::tr("service / backup / heavy");
    if (adj < 900)    return QObject::tr("home / previous / B services");
    return QObject::tr("cached — among the first lmkd kills");
}

QString kindName(Kind kind)
{
    switch (kind) {
    case Kind::Java:   return QObject::tr("Java crash");
    case Kind::Native: return QObject::tr("Native crash");
    case Kind::Anr:    return QObject::tr("ANR");
    }
    return QString();
}

/** "1 Java crash", "12 Java crashes": the app ships no translations to do it. */
QString plural(qint64 n, const QString &one, const QString &many)
{
    return QStringLiteral("%1 %2").arg(n).arg(n == 1 ? one : many);
}

QString fileName(const QString &path)
{
    return path.section(QLatin1Char('/'), -1);
}

} // namespace

ProcessDetailsPanel::ProcessDetailsPanel(QWidget *parent)
    : QWidget(parent)
{
    using namespace UiComponents;

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_tabs = new QTabWidget(this);
    m_tabs->setObjectName(QStringLiteral("processDetailsTabs"));
    m_tabs->setDocumentMode(true);
    m_tabs->tabBar()->setElideMode(Qt::ElideNone);
    m_tabs->tabBar()->setExpanding(false);

    m_overview = makeText(m_tabs);

    // Crash: the text, with the tombstones / ANR traces it names to save.
    auto *crashPage = new QWidget(m_tabs);
    auto *crashLayout = new QVBoxLayout(crashPage);
    crashLayout->setContentsMargins(0, 0, 0, 0);
    crashLayout->setSpacing(4);
    m_crashBar = new QWidget(crashPage);
    auto *crashBar = new QHBoxLayout(m_crashBar);
    crashBar->setContentsMargins(0, 4, 0, 0);
    m_crashNote = new QLabel(m_crashBar);
    m_crashNote->setObjectName(QStringLiteral("lblProcessDetailsNote"));
    m_saveFile = Button::make(tr("Save tombstone / ANR trace…"), ButtonVariant::Secondary,
                              m_crashBar, ButtonSize::Small);
    m_saveFile->setToolTip(tr("Copy the whole file from the device: every thread's stack,\n"
                              "registers, memory maps — what a bug report needs"));
    m_saveMenu = new QMenu(m_saveFile);
    m_saveFile->setMenu(m_saveMenu);
    crashBar->addWidget(m_crashNote, 1);
    crashBar->addWidget(m_saveFile);
    m_crash = makeText(crashPage);
    crashLayout->addWidget(m_crashBar);
    crashLayout->addWidget(m_crash, 1);
    m_crashBar->hide();

    m_selinux = makeText(m_tabs);
    m_runtime = makeText(m_tabs);
    m_ram     = makeText(m_tabs);

    // Threads: the table, and the selected thread's kernel stack beside it.
    m_threadSplit = new QSplitter(Qt::Horizontal, m_tabs);
    m_threadSplit->setObjectName(QStringLiteral("splitterProcessThreads"));
    m_threadSplit->setChildrenCollapsible(false);
    m_threads = new QTreeWidget(m_threadSplit);
    m_threads->setObjectName(QStringLiteral("processThreadsView"));
    m_threads->setRootIsDecorated(false);
    m_threads->setUniformRowHeights(true);
    m_threads->setAlternatingRowColors(true);
    m_threads->setAllColumnsShowFocus(true);
    m_threads->setSelectionMode(QAbstractItemView::SingleSelection);
    m_threads->setHeaderLabels({tr("TID"), tr("Name"), tr("State"), tr("CPU now"), tr("CPU time"),
                                tr("Prio"), tr("Nice / RT"), tr("Policy"), tr("Core"),
                                tr("Kernel wait")});
    m_threads->headerItem()->setToolTip(CpuNowColumn,
                                        tr("Share of one core over the half-second sample"));
    m_threads->headerItem()->setToolTip(CpuTimeColumn, tr("User + system time since the thread started"));
    m_threads->headerItem()->setToolTip(CoreColumn, tr("The CPU it last ran on"));
    m_threads->headerItem()->setToolTip(WaitColumn, tr("wchan: the kernel function it sleeps in"));
    m_threads->setColumnWidth(TidColumn, 70);
    m_threads->setColumnWidth(NameColumn, 170);
    m_threads->setColumnWidth(StateColumn, 50);
    m_threads->setColumnWidth(CpuNowColumn, 90);
    m_threads->setColumnWidth(CpuTimeColumn, 95);
    m_threads->setColumnWidth(PriorityColumn, 45);
    m_threads->setColumnWidth(NiceColumn, 70);
    m_threads->setColumnWidth(PolicyColumn, 100);
    m_threads->setColumnWidth(CoreColumn, 45);
    m_threads->setSortingEnabled(true);
    m_threads->sortByColumn(CpuNowColumn, Qt::DescendingOrder);
    m_threadStack = makeText(m_threadSplit);
    m_threadSplit->addWidget(m_threads);
    m_threadSplit->addWidget(m_threadStack);
    m_threadSplit->setStretchFactor(0, 3);
    m_threadSplit->setStretchFactor(1, 2);

    m_tabs->addTab(m_overview, tr("Overview"));
    m_tabs->addTab(crashPage, tr("Crash"));
    m_tabs->addTab(m_selinux, tr("SELinux"));
    m_tabs->addTab(m_runtime, tr("Runtime"));
    m_tabs->addTab(m_ram, tr("RAM"));
    m_tabs->addTab(m_threadSplit, tr("Threads"));
    m_tabs->setTabToolTip(CrashTab, tr("Why it died: crash stacks, tombstones, ANR traces and the\n"
                                       "exit records ActivityManager keeps for apps"));
    m_tabs->setTabToolTip(SelinuxTab, tr("avc denials of this process in the kernel log and logcat"));
    m_tabs->setTabToolTip(RuntimeTab, tr("What it is doing now: state, kernel wait, CPU, memory,\n"
                                         "OOM score, scheduling, cgroups, capabilities"));
    m_tabs->setTabToolTip(RamTab, tr("Its memory: PSS, USS, RSS, swap and DMA-BUFs, the largest\n"
                                     "mappings, dumpsys meminfo, and how PSS moved between readings"));
    m_tabs->setTabToolTip(ThreadsTab, tr("Every thread with the CPU it uses now and where it waits\n"
                                         "in the kernel; select one for its kernel stack"));

    // Corner: when it was read, and read it again.
    auto *corner = new QWidget(m_tabs);
    auto *cornerLayout = new QHBoxLayout(corner);
    cornerLayout->setContentsMargins(0, 0, 4, 0);
    cornerLayout->setSpacing(6);
    m_status = new QLabel(corner);
    m_status->setObjectName(QStringLiteral("lblProcessDetailsNote"));
    m_reload = Button::make(tr("Read again"), ButtonVariant::Ghost, corner, ButtonSize::Small);
    m_reload->setIcon(QIcon(QStringLiteral(":/icons/refresh.svg")));
    m_reload->setToolTip(tr("Read this process from the device again.\n"
                            "Crash, SELinux, Runtime, RAM and Threads are read when a process\n"
                            "is selected — not by Refresh or Live. Each reading of a process\n"
                            "adds a point to its memory trend in the RAM tab."));
    m_reload->setEnabled(false);
    cornerLayout->addWidget(m_status);
    cornerLayout->addWidget(m_reload);
    m_tabs->setCornerWidget(corner, Qt::TopRightCorner);

    layout->addWidget(m_tabs);

    QSettings settings;
    m_tabs->setCurrentIndex(qBound(0, settings.value(QLatin1String(kTabKey), 0).toInt(), int(ThreadsTab)));
    const QByteArray split = settings.value(QLatin1String(kThreadSplit)).toByteArray();
    if (!split.isEmpty())
        m_threadSplit->restoreState(split);
    else
        m_threadSplit->setSizes({600, 400});

    connect(m_tabs, &QTabWidget::currentChanged, this, [](int index) {
        QSettings().setValue(QLatin1String(kTabKey), index);
    });
    connect(m_threadSplit, &QSplitter::splitterMoved, this, [this]() {
        QSettings().setValue(QLatin1String(kThreadSplit), m_threadSplit->saveState());
    });
    connect(m_reload, &QPushButton::clicked, this, &ProcessDetailsPanel::reloadRequested);
    connect(m_threads, &QTreeWidget::currentItemChanged, this, &ProcessDetailsPanel::showThreadStack);
    connect(m_saveMenu, &QMenu::triggered, this, [this](QAction *action) {
        emit saveFileRequested(action->data().toString());
    });

    clearDetails(QString());
}

QPlainTextEdit *ProcessDetailsPanel::makeText(QWidget *parent)
{
    auto *view = new QPlainTextEdit(parent);
    view->setObjectName(QStringLiteral("processDetailsView"));
    view->setReadOnly(true);
    view->setLineWrapMode(QPlainTextEdit::NoWrap);
    return view;
}

void ProcessDetailsPanel::setText(QPlainTextEdit *view, const QString &text)
{
    if (view->toPlainText() != text)
        view->setPlainText(text);
}

void ProcessDetailsPanel::setOverview(const QString &text)
{
    setText(m_overview, text);
}

void ProcessDetailsPanel::setTitles(int crashes, bool crashAlert, int denials, bool denialAlert,
                                    int threads)
{
    auto title = [](const QString &name, int count, bool alert) {
        QString text = count > 0 ? QStringLiteral("%1 (%2)").arg(name).arg(count) : name;
        return alert ? QStringLiteral("⚠ ") + text : text;
    };
    m_tabs->setTabText(CrashTab, title(tr("Crash"), crashes, crashAlert));
    m_tabs->setTabText(SelinuxTab, title(tr("SELinux"), denials, denialAlert));
    m_tabs->setTabText(ThreadsTab, title(tr("Threads"), threads, false));
}

void ProcessDetailsPanel::clearDetails(const QString &reason)
{
    m_haveDetails = false;
    m_details = ProcessDetails();
    const QString text = reason.isEmpty()
        ? tr("Select a process: its crashes, SELinux denials, runtime state, memory and threads\n"
             "are read from the device when it is selected.")
        : reason;
    setText(m_crash, text);
    setText(m_selinux, text);
    setText(m_runtime, text);
    setText(m_ram, text);
    m_tabs->setTabText(RamTab, tr("RAM"));
    m_threads->clear();
    m_threadStack->clear();
    m_crashBar->hide();
    m_status->clear();
    m_reload->setEnabled(false);
    setTitles(0, false, 0, false, 0);
}

void ProcessDetailsPanel::setLoading(const QString &name)
{
    m_haveDetails = false;
    const QString text = tr("Reading %1 from the device…").arg(name);
    m_crash->setPlainText(text);
    m_selinux->setPlainText(text);
    m_runtime->setPlainText(text);
    m_ram->setPlainText(text);
    m_tabs->setTabText(RamTab, tr("RAM"));
    m_threads->clear();
    m_threadStack->setPlainText(text);
    m_crashBar->hide();
    m_status->setText(tr("reading…"));
    m_reload->setEnabled(false);
    setTitles(0, false, 0, false, 0);
}

void ProcessDetailsPanel::setDetails(const ProcessDetails &details)
{
    const bool sameProcess = m_haveDetails && m_details.request.key == details.request.key
                          && m_details.request.pid == details.request.pid;
    m_details = details;
    m_haveDetails = true;
    m_reload->setEnabled(true);

    if (!details.error.isEmpty() && details.uptimeMs < 0) {
        const QString text = tr("Could not read %1: %2").arg(details.request.name, details.error);
        setText(m_crash, text);
        setText(m_selinux, text);
        setText(m_runtime, text);
        setText(m_ram, text);
        m_threads->clear();
        m_threadStack->clear();
        m_crashBar->hide();
        m_status->setText(tr("failed at %1").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))));
        setTitles(0, false, 0, false, 0);
        return;
    }

    // A new process starts at the top; the same one read again keeps its place.
    auto put = [sameProcess](QPlainTextEdit *view, const QString &text) {
        if (sameProcess)
            setText(view, text);
        else
            view->setPlainText(text);
    };
    put(m_crash, crashText(details));
    put(m_selinux, selinuxText(details));
    put(m_runtime, runtimeText(details));

    // Each reading of a running process is a point of its memory trend.
    const QHash<QString, qint64> &rollup = details.rollupKb;
    if (details.running && rollup.contains(QStringLiteral("Pss"))) {
        MemorySample sample;
        sample.atMs     = QDateTime::currentMSecsSinceEpoch();
        sample.pssKb    = rollup.value(QStringLiteral("Pss"));
        sample.rssKb    = rollup.value(QStringLiteral("Rss"), -1);
        sample.swapKb   = rollup.value(QStringLiteral("Swap"), -1);
        sample.ussKb    = rollup.value(QStringLiteral("Private_Dirty"))
                        + rollup.value(QStringLiteral("Private_Clean"));
        sample.dmabufKb = details.dmabufRssKb;
        QVector<MemorySample> &history = m_memoryHistory[details.request.key + QLatin1Char('#')
                                                         + QString::number(details.request.pid)];
        history.append(sample);
        if (history.size() > kMaxMemorySamples)
            history.removeFirst();
        m_tabs->setTabText(RamTab, tr("RAM (%1)").arg(kb(sample.pssKb)));
    } else {
        m_tabs->setTabText(RamTab, tr("RAM"));
    }
    put(m_ram, ramText(details));
    fillThreads(details);
    fillSaveMenu(details);

    int enforced = 0;
    for (const SelinuxDenial &x : details.denials)
        enforced += x.permissive ? 0 : 1;
    int crashes = 0;
    for (const CrashReport &r : details.crashes)
        crashes += r.earlierBoot ? 0 : 1;
    setTitles(int(details.crashes.size()), crashes > 0, int(details.denials.size()), enforced > 0,
              int(details.threads.size()));
    m_status->setText(tr("read at %1").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))));
}

QString ProcessDetailsPanel::clock(const ProcessDetails &d, qint64 epochMs, bool withMs) const
{
    if (epochMs < 0)
        return QString();
    return QDateTime::fromMSecsSinceEpoch(epochMs, QTimeZone::utc())
        .addSecs(qint64(d.utcOffsetMinutes) * 60)
        .toString(withMs ? QStringLiteral("MM-dd HH:mm:ss.zzz") : QStringLiteral("MM-dd HH:mm:ss"));
}

// ── Crash ───────────────────────────────────────────────────────────────────

QString ProcessDetailsPanel::crashText(const ProcessDetails &d) const
{
    const QString name = d.request.name;
    QStringList out;
    if (d.request.kernelThread) {
        out << tr("%1 is a kernel thread: it has no crash buffer, tombstone or ANR trace.").arg(name)
            << tr("Kernel problems (oops, panic, watchdog) are in the kernel log — Logcat tab, Kernel.");
        return out.join(QLatin1Char('\n'));
    }

    // Identical crashes (same exception / signal and top frames) are one group.
    struct Group {
        QVector<const CrashReport *> reports;   // oldest first
    };
    QVector<Group> groups;
    QHash<QString, int> bySignature;
    int java = 0, native = 0, anr = 0;
    for (const CrashReport &r : d.crashes) {
        const QString key = QString::number(int(r.kind)) + QLatin1Char('#') + r.signature;
        if (!bySignature.contains(key)) {
            bySignature.insert(key, int(groups.size()));
            groups.append(Group());
        }
        groups[bySignature.value(key)].reports.append(&r);
        switch (r.kind) {
        case Kind::Java:   ++java;   break;
        case Kind::Native: ++native; break;
        case Kind::Anr:    ++anr;    break;
        }
    }
    std::stable_sort(groups.begin(), groups.end(), [](const Group &a, const Group &b) {
        return a.reports.last()->epochMs > b.reports.last()->epochMs;
    });

    // ── Summary
    if (d.crashes.isEmpty() && d.exits.isEmpty()) {
        out << tr("No crash, native crash or ANR of %1 is left on the device.").arg(name);
    } else {
        QStringList parts;
        auto kinds = [&groups](Kind kind) {
            int n = 0;
            for (const Group &g : groups)
                n += g.reports.first()->kind == kind ? 1 : 0;
            return n;
        };
        if (java > 0)
            parts << plural(java, tr("Java crash"), tr("Java crashes"))
                         + (kinds(Kind::Java) > 1 ? tr(" of %1 kinds").arg(kinds(Kind::Java)) : QString());
        if (native > 0)
            parts << plural(native, tr("native crash"), tr("native crashes"))
                         + (kinds(Kind::Native) > 1 ? tr(" of %1 kinds").arg(kinds(Kind::Native)) : QString());
        if (anr > 0)
            parts << plural(anr, tr("ANR"), tr("ANRs"));
        if (!d.exits.isEmpty())
            parts << plural(d.exits.size(), tr("exit record"), tr("exit records"));
        out << name + QLatin1String(":  ") + parts.join(QStringLiteral(" · "));
    }
    out << QString();

    // ── Exit records: why ActivityManager says it ended
    if (!d.exits.isEmpty()) {
        QMap<QString, int> tally;
        for (const ExitRecord &e : d.exits)
            ++tally[e.reason.isEmpty() ? tr("unknown") : e.reason];
        QStringList counts;
        for (auto it = tally.cbegin(); it != tally.cend(); ++it)
            counts << QStringLiteral("%1 ×%2").arg(it.key()).arg(it.value());
        out << tr("Why it ended — ActivityManager's exit records, newest first (kept across reboots)");
        out << QStringLiteral("  ") + counts.join(QStringLiteral(" · "));
        for (int i = 0; i < d.exits.size() && i < kMaxExitRecords; ++i) {
            const ExitRecord &e = d.exits.at(i);
            QStringList extra;
            if (!e.subreason.isEmpty())
                extra << e.subreason;
            if (e.status != 0)
                extra << tr("status %1").arg(e.status);
            if (!e.rss.isEmpty() && e.rss != QLatin1String("0.00"))
                extra << tr("rss %1").arg(e.rss);
            if (!e.description.isEmpty())
                extra << e.description;
            if (e.earlierBoot)
                extra << tr("earlier boot");
            out << QStringLiteral("  %1  pid %2  %3%4")
                       .arg(e.time.mid(5, 14), QString::number(e.pid).leftJustified(6),
                            e.reason.leftJustified(26),
                            extra.isEmpty() ? QString() : QLatin1String("  ") + extra.join(QStringLiteral(" · ")));
        }
        if (d.exits.size() > kMaxExitRecords)
            out << QStringLiteral("  … ") + plural(d.exits.size() - kMaxExitRecords, tr("older record"), tr("older records"));
        out << QString();
    } else if (d.request.app && d.exitsRead) {
        out << tr("ActivityManager has no exit record of %1.").arg(name) << QString();
    }

    // ── Crashes, newest kind first
    for (const Group &g : std::as_const(groups)) {
        const CrashReport &last  = *g.reports.last();
        const CrashReport &first = *g.reports.first();
        QStringList head;
        head << (g.reports.size() > 1 ? QStringLiteral("%1 ×%2").arg(kindName(last.kind)).arg(g.reports.size())
                                      : kindName(last.kind));
        head << (g.reports.size() > 1 ? tr("last %1").arg(clock(d, last.epochMs)) : clock(d, last.epochMs));
        if (last.pid > 0)
            head.last() += last.tid > 0 && last.tid != last.pid
                ? tr(" (pid %1, tid %2)").arg(last.pid).arg(last.tid)
                : tr(" (pid %1)").arg(last.pid);
        if (g.reports.size() > 1)
            head << tr("first %1").arg(clock(d, first.epochMs, false));

        // Newest first: the pids worth looking up are the recent ones.
        QStringList pids, files;
        bool earlier = false, thisBoot = false;
        for (auto it = g.reports.crbegin(); it != g.reports.crend(); ++it) {
            const CrashReport *r = *it;
            if (r->pid > 0 && !pids.contains(QString::number(r->pid)))
                pids << QString::number(r->pid);
            if (!r->file.isEmpty())
                files << fileName(r->file);
            (r->earlierBoot ? earlier : thisBoot) = true;
        }
        if (pids.size() > 1)
            head << tr("pids %1%2").arg(pids.mid(0, kMaxPidsListed).join(QLatin1String(", ")),
                                        pids.size() > kMaxPidsListed
                                            ? tr(", … (%1 in all)").arg(pids.size()) : QString());
        if (!files.isEmpty())
            head << files.mid(0, 3).join(QLatin1String(", "))
                        + (files.size() > 3 ? QStringLiteral(", …") : QString());
        if (earlier)
            head << (thisBoot ? tr("this and earlier boots") : tr("earlier boot"));

        out << QStringLiteral("▶ ") + head.join(QStringLiteral("   ·   "));
        out << QStringLiteral("  ") + last.title;
        for (int i = 0; i < last.lines.size() && i < kMaxStackLines; ++i)
            out << QStringLiteral("  ") + last.lines.at(i);
        if (last.lines.size() > kMaxStackLines)
            out << QStringLiteral("  … ") + plural(last.lines.size() - kMaxStackLines, tr("more line"), tr("more lines"));
        out << QString();
    }

    QStringList looked{tr("logcat crash buffer (this boot)"), QStringLiteral("/data/tombstones"),
                       QStringLiteral("/data/anr")};
    if (d.request.app)
        looked << QStringLiteral("dumpsys activity exit-info");
    out << tr("Looked in: %1").arg(looked.join(QStringLiteral(" · ")));
    if (!d.request.app && d.crashes.isEmpty())
        out << tr("init's exit statuses of a service are in Overview → History.");
    return out.join(QLatin1Char('\n'));
}

void ProcessDetailsPanel::fillSaveMenu(const ProcessDetails &d)
{
    m_saveMenu->clear();
    QStringList seen;
    for (int i = int(d.crashes.size()) - 1; i >= 0; --i) {   // newest first
        const CrashReport &r = d.crashes.at(i);
        if (r.file.isEmpty() || seen.contains(r.file))
            continue;
        seen << r.file;
        QString label = QStringLiteral("%1   %2").arg(fileName(r.file), clock(d, r.epochMs, false));
        if (r.earlierBoot)
            label += tr("   (earlier boot)");
        QAction *action = m_saveMenu->addAction(label);
        action->setData(r.file);
    }
    m_crashBar->setVisible(!seen.isEmpty());
    m_crashNote->setText(seen.isEmpty() ? QString()
                         : plural(seen.size(), tr("file"), tr("files"))
                               + tr(" on the device — the summary below shows only the crashing thread"));
}

// ── SELinux ─────────────────────────────────────────────────────────────────

QString ProcessDetailsPanel::selinuxText(const ProcessDetails &d) const
{
    const ProcessDetailsRequest &request = d.request;
    QStringList out;

    out << row(tr("SELinux"), d.selinuxMode.isEmpty() ? tr("mode unknown") : d.selinuxMode);
    if (request.label.isEmpty()) {
        out << row(tr("Context"), tr("unknown — denials matched by its pids and thread name"));
    } else if (request.labelShared) {
        out << row(tr("Context"), tr("%1 — other processes run in it too:").arg(request.label));
        out << row(QString(), tr("only denials with this process's pids, tids or thread name are shown"));
    } else {
        out << row(tr("Context"), tr("%1 — only this process runs in it").arg(request.label));
    }
    out << QString();

    if (d.denials.isEmpty()) {
        out << tr("No SELinux denial of %1 in the kernel log or the logcat events buffer.").arg(request.name);
        out << tr("(Both keep only their newest lines: early-boot denials are gone once they wrap.)");
        return out.join(QLatin1Char('\n'));
    }

    // One line per kind: what was denied on what.
    struct DenialKind {
        QString perms, tcontext, tclass, target, comm;
        bool    permissive = false;
        int     count = 0;
        qint64  first = -1, last = -1;
    };
    QVector<DenialKind> kinds;
    QHash<QString, int> byKey;
    auto when = [&d](const SelinuxDenial &x) {
        if (x.epochMs >= 0)
            return x.epochMs;
        return d.bootEpochMs >= 0 && x.bootMs >= 0 ? d.bootEpochMs + x.bootMs : qint64(-1);
    };
    int enforced = 0;
    for (const SelinuxDenial &x : d.denials) {
        const QString key = x.perms + QLatin1Char('|') + x.tcontext + QLatin1Char('|') + x.tclass
                          + QLatin1Char('|') + (x.permissive ? QLatin1Char('1') : QLatin1Char('0'));
        if (!byKey.contains(key)) {
            byKey.insert(key, int(kinds.size()));
            DenialKind k;
            k.perms = x.perms;
            k.tcontext = x.tcontext;
            k.tclass = x.tclass;
            k.permissive = x.permissive;
            kinds.append(k);
        }
        DenialKind &k = kinds[byKey.value(key)];
        ++k.count;
        const qint64 t = when(x);
        if (k.first < 0)
            k.first = t;
        k.last   = t;
        k.target = x.target.isEmpty() ? k.target : x.target;
        k.comm   = x.comm.isEmpty() ? k.comm : x.comm;
        enforced += x.permissive ? 0 : 1;
    }
    std::stable_sort(kinds.begin(), kinds.end(), [](const DenialKind &a, const DenialKind &b) {
        if (a.permissive != b.permissive)
            return !a.permissive;   // the ones that were really blocked first
        return a.count != b.count ? a.count > b.count : a.last > b.last;
    });

    QString headline = plural(d.denials.size(), tr("denial"), tr("denials"))
                     + tr(" of ") + plural(kinds.size(), tr("kind"), tr("kinds"));
    if (enforced > 0)
        headline += tr(" — %1 blocked (permissive=0)").arg(enforced);
    else if (d.selinuxMode.compare(QLatin1String("Permissive"), Qt::CaseInsensitive) == 0)
        headline += tr(" — logged, not blocked: the device is permissive; enforcing would block them");
    else
        headline += tr(" — logged, not blocked: the domain is permissive");
    out << headline << QString();

    for (const DenialKind &k : std::as_const(kinds)) {
        out << QStringLiteral("  ×%1 { %2 }  %3  %4   %5")
                   .arg(QString::number(k.count).leftJustified(4), k.perms,
                        k.tclass, k.tcontext,
                        k.permissive ? tr("permissive") : tr("BLOCKED"));
        QStringList detail;
        // The adb root shell's own commands (this tool's too) hand their fds and
        // pipes to the process: not something the process's policy needs.
        if (k.tcontext.startsWith(QLatin1String("u:r:su:"))
            || k.tcontext.startsWith(QLatin1String("u:r:shell:")))
            detail << tr("from an adb shell command — likely this tool's own");
        if (!k.target.isEmpty())
            detail << k.target;
        if (!k.comm.isEmpty())
            detail << tr("comm %1").arg(k.comm);
        if (k.last >= 0)
            detail << (k.count > 1 ? tr("last %1 · first %2").arg(clock(d, k.last, false), clock(d, k.first, false))
                                   : clock(d, k.last, false));
        out << QStringLiteral("        ") + detail.join(QStringLiteral(" · "));
    }

    out << QString() << tr("Latest lines (newest last)");
    const int from = qMax(0, int(d.denials.size()) - kMaxRawDenials);
    for (int i = from; i < d.denials.size(); ++i) {
        const SelinuxDenial &x = d.denials.at(i);
        QString raw = x.raw;
        const int avc = raw.indexOf(QLatin1String("avc:"));
        if (avc > 0)
            raw = raw.mid(avc);
        out << QStringLiteral("  %1  %2").arg(clock(d, when(x)).leftJustified(18), raw.simplified());
    }
    return out.join(QLatin1Char('\n'));
}

// ── Runtime ─────────────────────────────────────────────────────────────────

QString ProcessDetailsPanel::runtimeText(const ProcessDetails &d) const
{
    const ProcessDetailsRequest &request = d.request;
    if (!d.running) {
        return request.pid > 0
            ? tr("%1 (pid %2) is gone: /proc/%2 no longer exists. Refresh the tree.")
                  .arg(request.name).arg(request.pid)
            : tr("%1 is not running — nothing to read in /proc.\n"
                 "Its crashes and SELinux denials are in the other tabs.").arg(request.name);
    }
    const QHash<QString, QString> &status = d.status;
    const QStringList &stat = d.stat;
    auto statField = [&stat](int index) { return index < stat.size() ? stat.at(index).toLongLong() : 0; };

    QStringList out;
    const QChar state = stat.isEmpty() || stat.first().isEmpty() ? QChar() : stat.first().at(0);
    QString stateText = QStringLiteral("%1 (%2)").arg(state).arg(stateName(state));
    if (!d.wchan.isEmpty())
        stateText += tr(" — in %1").arg(d.wchan);
    out << row(tr("State"), stateText);

    // stat fields after "(comm)": utime 11, stime 12, starttime 19.
    const qint64 startMs = statField(19) * 10;
    const qint64 ageMs   = d.uptimeMs >= 0 ? d.uptimeMs - startMs : -1;
    if (ageMs >= 0)
        out << row(tr("Running for"), tr("%1   (started %2 after boot, %3)")
                                          .arg(duration(ageMs), ProcessTreeModel::formatBootTime(startMs),
                                               clock(d, d.bootEpochMs >= 0 ? d.bootEpochMs + startMs : -1)));

    out << row(tr("CPU now"), d.cpuNowPercent < 0
                                  ? tr("not measured")
                                  : tr("%1 of one core   (sampled over %2 s)")
                                        .arg(percent(d.cpuNowPercent))
                                        .arg(d.sampleSeconds, 0, 'f', 2));
    const double user = statField(11) / 100.0, system = statField(12) / 100.0;
    QString cpu = tr("user %1 s · system %2 s").arg(user, 0, 'f', 2).arg(system, 0, 'f', 2);
    if (ageMs > 0)
        cpu += tr(" · %1 of one core on average").arg(percent((user + system) * 1000.0 * 100.0 / ageMs));
    out << row(tr("CPU total"), cpu);

    QStringList mem;
    mem << tr("RSS %1").arg(memory(status.value(QStringLiteral("VmRSS"))));
    QStringList split;
    if (status.contains(QStringLiteral("RssAnon")))
        split << tr("anon %1").arg(memory(status.value(QStringLiteral("RssAnon"))));
    if (status.contains(QStringLiteral("RssFile")))
        split << tr("file %1").arg(memory(status.value(QStringLiteral("RssFile"))));
    if (status.contains(QStringLiteral("RssShmem")))
        split << tr("shmem %1").arg(memory(status.value(QStringLiteral("RssShmem"))));
    if (!split.isEmpty())
        mem.last() += QStringLiteral(" (") + split.join(QLatin1String(", ")) + QLatin1Char(')');
    if (status.contains(QStringLiteral("VmHWM")))
        mem << tr("peak %1").arg(memory(status.value(QStringLiteral("VmHWM"))));
    if (status.contains(QStringLiteral("VmSwap")))
        mem << tr("swap %1").arg(memory(status.value(QStringLiteral("VmSwap"))));
    if (status.contains(QStringLiteral("VmSize")))
        mem << tr("virtual %1").arg(memory(status.value(QStringLiteral("VmSize"))));
    if (status.contains(QStringLiteral("VmRSS")))
        out << row(tr("Memory"), mem.join(QStringLiteral(" · ")));

    // Threads: how many, which are stuck, which are busy.
    int running = 0;
    QStringList stuck;
    QVector<const ThreadSample *> busy;
    for (const ThreadSample &t : d.threads) {
        if (t.state == QLatin1Char('R'))
            ++running;
        if (t.state == QLatin1Char('D'))
            stuck << (t.wchan.isEmpty() ? QStringLiteral("%1 (%2)").arg(t.name).arg(t.tid)
                                        : tr("%1 (%2) in %3").arg(t.name).arg(t.tid).arg(t.wchan));
        if (t.cpuNowPercent >= kBusyThreshold)
            busy.append(&t);
    }
    out << row(tr("Threads"), tr("%1 · %2 running · %3 in uninterruptible sleep (D)")
                                  .arg(d.threads.size()).arg(running).arg(stuck.size()));
    if (!stuck.isEmpty())
        out << row(QString(), QStringLiteral("⚠ D: ") + stuck.mid(0, 5).join(QLatin1String(", ")));
    std::sort(busy.begin(), busy.end(), [](const ThreadSample *a, const ThreadSample *b) {
        return a->cpuNowPercent > b->cpuNowPercent;
    });
    if (!busy.isEmpty()) {
        QStringList names;
        for (int i = 0; i < busy.size() && i < kMaxBusyThreads; ++i)
            names << QStringLiteral("%1 (%2) %3").arg(busy.at(i)->name).arg(busy.at(i)->tid)
                         .arg(percent(busy.at(i)->cpuNowPercent));
        out << row(tr("Busiest now"), names.join(QStringLiteral(" · ")));
    }
    if (d.openFiles >= 0)
        out << row(tr("Open files"), QString::number(d.openFiles));

    if (d.haveOom)
        out << row(tr("OOM"), tr("oom_score_adj %1 (%2) · oom_score %3")
                                  .arg(d.oomScoreAdj).arg(oomMeaning(d.oomScoreAdj)).arg(d.oomScore));

    // policy 38, rt_priority 37, priority 15, nice 16, processor 36.
    const int policy = int(statField(38));
    QString sched = ProcessDetailsParser::schedulingPolicyName(policy);
    if (policy == 1 || policy == 2)
        sched += tr(" · RT priority %1").arg(statField(37));
    else
        sched += tr(" · nice %1").arg(statField(16));
    sched += tr(" · priority %1").arg(statField(15));
    if (status.contains(QStringLiteral("Cpus_allowed_list")))
        sched += tr(" · CPUs %1").arg(status.value(QStringLiteral("Cpus_allowed_list")));
    sched += tr(" · last on CPU %1").arg(statField(36));
    out << row(tr("Scheduling"), sched);

    QStringList groups;
    for (const QString &line : d.cgroups) {
        const QString controller = line.section(QLatin1Char(':'), 1, 1);
        const QString path = line.section(QLatin1Char(':'), 2);
        groups << (controller.isEmpty() ? tr("v2 %1").arg(path) : QStringLiteral("%1 %2").arg(controller, path));
    }
    if (!groups.isEmpty())
        out << row(tr("cgroups"), groups.join(QStringLiteral(" · ")));

    out << row(tr("Context sw."), tr("voluntary %1 · involuntary %2")
                                     .arg(number(status.value(QStringLiteral("voluntary_ctxt_switches")).toLongLong()),
                                          number(status.value(QStringLiteral("nonvoluntary_ctxt_switches")).toLongLong())));

    const QString uid = status.value(QStringLiteral("Uid")).section(QLatin1Char(' '), 0, 0);
    const QString gid = status.value(QStringLiteral("Gid")).section(QLatin1Char(' '), 0, 0);
    const QStringList extraGroups = status.value(QStringLiteral("Groups")).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    out << row(tr("Identity"), tr("uid %1 · gid %2 · groups %3")
                                   .arg(uid, gid, extraGroups.isEmpty() ? tr("none") : extraGroups.join(QLatin1Char(','))));

    auto caps = [](const QString &mask) {
        const QStringList names = ProcessDetailsParser::capabilityNames(mask);
        if (names.isEmpty())
            return QObject::tr("none");
        if (names.size() >= 38)
            return QObject::tr("all (%1)").arg(mask);
        return names.join(QLatin1Char(' '));
    };
    if (status.contains(QStringLiteral("CapEff")))
        out << row(tr("Capabilities"), caps(status.value(QStringLiteral("CapEff"))));
    const QString ambient = status.value(QStringLiteral("CapAmb"));
    if (!ambient.isEmpty() && !ProcessDetailsParser::capabilityNames(ambient).isEmpty())
        out << row(tr("  ambient"), caps(ambient));

    const int seccomp = status.value(QStringLiteral("Seccomp")).toInt();
    QString security = seccomp == 2 ? tr("seccomp filter") : seccomp == 1 ? tr("seccomp strict") : tr("no seccomp");
    if (status.value(QStringLiteral("NoNewPrivs")) == QLatin1String("1"))
        security += tr(" · no_new_privs");
    out << row(tr("Sandbox"), security);

    const int tracer = status.value(QStringLiteral("TracerPid")).toInt();
    if (tracer > 0)
        out << row(tr("Traced by"), tr("pid %1 — a debugger or strace is attached").arg(tracer));

    out << QString();
    if (d.kernelStack.isEmpty()) {
        out << tr("Kernel stack of the main thread: not readable (needs adb root)");
    } else {
        out << tr("Kernel stack of the main thread%1").arg(d.wchan.isEmpty() ? QString() : tr("  (waiting in %1)").arg(d.wchan));
        for (const QString &frame : d.kernelStack)
            out << QStringLiteral("  ") + frame;
    }
    return out.join(QLatin1Char('\n'));
}

// ── RAM ─────────────────────────────────────────────────────────────────────

QString ProcessDetailsPanel::ramText(const ProcessDetails &d) const
{
    const ProcessDetailsRequest &request = d.request;
    if (request.kernelThread)
        return tr("%1 is a kernel thread: it has no user-space memory of its own.").arg(request.name);
    if (!d.running) {
        return request.pid > 0
            ? tr("%1 (pid %2) is gone: /proc/%2 no longer exists. Refresh the tree.")
                  .arg(request.name).arg(request.pid)
            : tr("%1 is not running — no memory to read.\n"
                 "For an app, the Crash tab's exit records give its RSS when it ended.").arg(request.name);
    }

    QStringList out;
    const QHash<QString, qint64> &r = d.rollupKb;
    auto v = [&r](const char *key) { return r.value(QLatin1String(key), -1); };
    auto parts = [](const QList<QPair<QString, qint64>> &items) {
        QStringList text;
        for (const auto &item : items) {
            if (item.second >= 0)
                text << QStringLiteral("%1 %2").arg(item.first, kb(item.second));
        }
        return text.join(QStringLiteral(" · "));
    };
    auto line = [](const QString &label, qint64 value, const QString &detail) {
        return row(label, kb(value).leftJustified(10) + QLatin1String("  ") + detail);
    };

    if (r.isEmpty()) {
        out << tr("/proc/%1/smaps_rollup is not readable (needs adb root, or a kernel older than 4.14).")
                   .arg(request.pid);
    } else {
        const qint64 uss = v("Private_Dirty") + v("Private_Clean");
        out << line(tr("PSS"), v("Pss"), parts({{tr("anon"), v("Pss_Anon")}, {tr("file"), v("Pss_File")},
                                                {tr("shmem"), v("Pss_Shmem")}}));
        out << row(QString(), tr("its share: a page used by n processes counts 1/n here — what Android adds up"));
        out << line(tr("USS"), uss, parts({{tr("private dirty"), v("Private_Dirty")},
                                           {tr("private clean"), v("Private_Clean")}}));
        out << row(QString(), tr("pages only it uses — what killing it gives back"));
        QString rss = parts({{tr("shared clean"), v("Shared_Clean")}, {tr("shared dirty"), v("Shared_Dirty")}});
        if (d.status.contains(QStringLiteral("VmHWM")))
            rss += tr(" · peak %1").arg(memory(d.status.value(QStringLiteral("VmHWM"))));
        out << line(tr("RSS"), v("Rss"), rss);
        out << line(tr("Swap"), v("Swap"), tr("in zram · SwapPss %1").arg(kb(v("SwapPss"))));
        if (v("Locked") > 0)
            out << line(tr("Locked"), v("Locked"), tr("mlock()ed — never swapped or reclaimed"));
    }
    if (d.dmabufRssKb >= 0)
        out << line(tr("DMA-BUF"), d.dmabufRssKb,
                    tr("graphics / camera / video buffers it maps or holds — not in PSS or RSS"));
    out << QString();

    // The device around it.
    const QHash<QString, qint64> &sys = d.systemKb;
    const qint64 total = sys.value(QStringLiteral("MemTotal"), -1);
    if (total > 0) {
        QString device = tr("%1 RAM · %2 available").arg(kb(total), kb(sys.value(QStringLiteral("MemAvailable"), -1)));
        const qint64 swapTotal = sys.value(QStringLiteral("SwapTotal"), 0);
        if (swapTotal > 0)
            device += tr(" · swap %1 of %2 used").arg(kb(swapTotal - sys.value(QStringLiteral("SwapFree"), 0)),
                                                      kb(swapTotal));
        out << row(tr("Device"), device);
        if (v("Pss") >= 0)
            out << row(tr("Its share"), tr("%1 % of RAM (PSS + SwapPss)")
                                            .arg((v("Pss") + qMax<qint64>(0, v("SwapPss"))) * 100.0 / total, 0, 'f', 1));
    }
    static const QRegularExpression avg(QStringLiteral(R"(^(some|full)\s+avg10=([\d.]+)\s+avg60=([\d.]+))"));
    QStringList stalls;
    for (const QString &p : d.pressure) {
        if (const auto m = avg.match(p); m.hasMatch())
            stalls << tr("%1 %2 % / %3 %").arg(m.captured(1), m.captured(2), m.captured(3));
    }
    if (!stalls.isEmpty())
        out << row(tr("Pressure"), stalls.join(QStringLiteral(" · "))
                                       + tr("   (time stalled on memory, last 10 s / 60 s)"));

    // ── Trend: the readings of this instance, this session.
    const QString identity = request.key + QLatin1Char('#') + QString::number(request.pid);
    const QVector<MemorySample> history = m_memoryHistory.value(identity);
    out << QString();
    if (history.size() < 2) {
        out << tr("Trend: press Read again later — each reading adds a point, so a leak shows as PSS that only grows.");
    } else {
        out << tr("Readings of pid %1 this session (Read again adds one)").arg(request.pid);
        const MemorySample &first = history.first();
        for (int i = 0; i < history.size(); ++i) {
            const MemorySample &s = history.at(i);
            QString pss = tr("PSS %1").arg(kb(s.pssKb));
            if (i > 0)
                pss += QStringLiteral(" (%1)").arg(kbDelta(s.pssKb - history.at(i - 1).pssKb));
            QString text = QStringLiteral("  %1   %2   USS %3   RSS %4   swap %5")
                               .arg(QDateTime::fromMSecsSinceEpoch(s.atMs).toString(QStringLiteral("HH:mm:ss")),
                                    pss.leftJustified(24), kb(s.ussKb).leftJustified(9),
                                    kb(s.rssKb).leftJustified(9), kb(s.swapKb));
            if (s.dmabufKb >= 0)
                text += tr("   DMA-BUF %1").arg(kb(s.dmabufKb));
            out << text;
        }
        const MemorySample &last = history.last();
        out << tr("  PSS %1, USS %2 in %3")
                   .arg(kbDelta(last.pssKb - first.pssKb), kbDelta(last.ussKb - first.ussKb),
                        duration(last.atMs - first.atMs));
    }

    // ── Where it goes: the largest mapped objects.
    if (!d.mappings.isEmpty()) {
        out << QString();
        out << tr("Largest mappings by PSS (%1 — %2 objects)").arg(d.mappingSource).arg(d.mappings.size());
        out << QStringLiteral("  %1 %2 %3 %4 %5   %6")
                   .arg(tr("PSS").rightJustified(9), tr("RSS").rightJustified(9),
                        tr("Priv dirty").rightJustified(11), tr("Priv clean").rightJustified(11),
                        tr("Swap").rightJustified(9), tr("object"));
        for (int i = 0; i < d.mappings.size() && i < kMaxMappings; ++i) {
            const MemoryMapping &m = d.mappings.at(i);
            out << QStringLiteral("  %1 %2 %3 %4 %5   %6")
                       .arg(kb(m.pssKb).rightJustified(9), kb(m.rssKb).rightJustified(9),
                            kb(m.privateDirtyKb).rightJustified(11), kb(m.privateCleanKb).rightJustified(11),
                            kb(m.swapKb).rightJustified(9), m.name);
        }
        if (d.mappings.size() > kMaxMappings)
            out << QStringLiteral("  … ") + plural(d.mappings.size() - kMaxMappings, tr("smaller object"),
                                                  tr("smaller objects"));
    }

    // ── Android's own breakdown, as an app developer knows it.
    if (!d.meminfo.isEmpty()) {
        out << QString() << tr("Android's breakdown — dumpsys meminfo %1   (its TOTAL PSS counts SwapPss too)")
                                .arg(request.pid);
        static const QStringList kSections{QStringLiteral("App Summary"), QStringLiteral("Objects"),
                                           QStringLiteral("SQL"), QStringLiteral("DATABASES"),
                                           QStringLiteral("Unreachable memory")};
        for (const QString &text : d.meminfo) {
            if (kSections.contains(text.trimmed()))
                out << QString();
            out << text;
        }
    }
    return out.join(QLatin1Char('\n'));
}

// ── Threads ─────────────────────────────────────────────────────────────────

void ProcessDetailsPanel::fillThreads(const ProcessDetails &d)
{
    const int keepTid = m_threads->currentItem() ? m_threads->currentItem()->data(TidColumn, Qt::UserRole).toInt() : 0;
    m_threads->setSortingEnabled(false);
    m_threads->clear();
    if (!d.running) {
        m_threadStack->setPlainText(runtimeText(d));
        m_threads->setSortingEnabled(true);
        return;
    }

    const QColor stuck = ColorScheme::instance().danger();
    const QColor busy  = ColorScheme::instance().warning();
    QTreeWidgetItem *select = nullptr;
    for (const ThreadSample &t : d.threads) {
        auto *item = new ThreadItem(m_threads);
        item->setText(TidColumn, QString::number(t.tid));
        item->setData(TidColumn, Qt::UserRole, t.tid);
        item->setText(NameColumn, t.name);
        item->setText(StateColumn, QString(t.state));
        item->setToolTip(StateColumn, stateName(t.state));
        item->setText(CpuNowColumn, percent(t.cpuNowPercent));
        item->setData(CpuNowColumn, Qt::UserRole, t.cpuNowPercent);
        item->setText(CpuTimeColumn, QStringLiteral("%1 s").arg(t.cpuTicks / 100.0, 0, 'f', 2));
        item->setData(CpuTimeColumn, Qt::UserRole, double(t.cpuTicks));
        item->setText(PriorityColumn, QString::number(t.priority));
        item->setData(PriorityColumn, Qt::UserRole, t.priority);
        const bool realtime = t.policy == 1 || t.policy == 2;
        item->setText(NiceColumn, realtime ? tr("RT %1").arg(t.rtPriority) : QString::number(t.nice));
        item->setData(NiceColumn, Qt::UserRole, realtime ? -100 - t.rtPriority : t.nice);
        item->setText(PolicyColumn, ProcessDetailsParser::schedulingPolicyName(t.policy));
        item->setText(CoreColumn, QString::number(t.lastCpu));
        item->setData(CoreColumn, Qt::UserRole, t.lastCpu);
        item->setText(WaitColumn, t.wchan);
        item->setTextAlignment(TidColumn, Qt::AlignRight | Qt::AlignVCenter);
        item->setTextAlignment(CpuNowColumn, Qt::AlignRight | Qt::AlignVCenter);
        item->setTextAlignment(CpuTimeColumn, Qt::AlignRight | Qt::AlignVCenter);
        if (t.state == QLatin1Char('D')) {
            for (int c = 0; c < ThreadColumnCount; ++c)
                item->setForeground(c, stuck);
            item->setToolTip(NameColumn, tr("Uninterruptible sleep: waiting in the kernel (driver, I/O)"));
        } else if (t.cpuNowPercent >= 10.0) {
            item->setForeground(CpuNowColumn, busy);
        }
        if (t.tid == keepTid || (!select && t.tid == d.request.pid))
            select = item;
    }
    m_threads->setSortingEnabled(true);
    if (select)
        m_threads->setCurrentItem(select);
    showThreadStack();
}

void ProcessDetailsPanel::showThreadStack()
{
    const QTreeWidgetItem *item = m_threads->currentItem();
    if (!item || !m_haveDetails) {
        if (m_haveDetails && m_details.running)
            m_threadStack->setPlainText(tr("Select a thread to see its kernel stack."));
        return;
    }
    const int tid = item->data(TidColumn, Qt::UserRole).toInt();
    for (const ThreadSample &t : std::as_const(m_details.threads)) {
        if (t.tid != tid)
            continue;
        QStringList out;
        out << QStringLiteral("%1  (tid %2)").arg(t.name).arg(t.tid);
        out << tr("%1 — %2").arg(t.state).arg(stateName(t.state))
                   + (t.wchan.isEmpty() ? QString() : tr(", in %1").arg(t.wchan));
        out << tr("CPU now %1 · total %2 s").arg(percent(t.cpuNowPercent)).arg(t.cpuTicks / 100.0, 0, 'f', 2);
        out << QString();
        if (t.kernelStack.isEmpty()) {
            out << tr("No kernel stack (needs adb root, or the thread just ended).");
        } else {
            out << tr("Kernel stack");
            for (const QString &frame : t.kernelStack)
                out << QStringLiteral("  ") + frame;
        }
        setText(m_threadStack, out.join(QLatin1Char('\n')));
        return;
    }
}
