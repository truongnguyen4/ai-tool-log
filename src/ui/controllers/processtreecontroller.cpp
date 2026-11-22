#include "processtreecontroller.h"

#include "components.h"
#include "processdetailspanel.h"
#include "processmonitor.h"
#include "processsnapshotparser.h"
#include "processtimelineview.h"
#include "processtreefilter.h"
#include "processtreemodel.h"

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyle>
#include <QTimeZone>
#include <QTimer>
#include <QTreeView>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <iterator>
#include <limits>

namespace {

using Model  = ProcessTreeModel;
using Kind   = ProcessEvent::Kind;
using Source = ProcessEvent::Source;

constexpr int    kSearchDebounceMs = 200;
constexpr int    kNotifyMs         = 10000;
constexpr int    kMaxNotified      = 3;
/** A kernel log that starts this soon after boot still holds the whole boot. */
constexpr qint64 kWholeBootMs      = 5000;
constexpr int    kLabelWidth       = 12;
constexpr int    kPidsPerLine      = 12;
/** After a kill, init or ActivityManager need a moment to start it again. */
constexpr int    kRefreshAfterKillMs = 2000;
/** The selection has to rest this long before its details are read. */
constexpr int    kDetailsDelayMs   = 200;
/** The kernel keeps 15 characters of a thread name. */
constexpr int    kCommLength       = 15;
const char kSaveDirKey[]  = "processes/saveDir";

/** Killing one of these takes the framework, the device or adb down with it. */
const QLatin1String kCoreProcesses[] = {
    QLatin1String("system_server"), QLatin1String("zygote"), QLatin1String("zygote64"),
    QLatin1String("surfaceflinger"), QLatin1String("servicemanager"),
    QLatin1String("hwservicemanager"), QLatin1String("vndservicemanager"),
    QLatin1String("vold"), QLatin1String("logd"), QLatin1String("lmkd"),
    QLatin1String("ueventd"), QLatin1String("keystore2"), QLatin1String("netd"),
    QLatin1String("apexd"), QLatin1String("adbd"),
};

const char kSplitterKey[] = "processes/splitterState";
const char kHeaderKey[]   = "processes/headerState";
const char kKernelKey[]   = "processes/showKernelThreads";
const char kTimelineKey[] = "processes/timelineShown";

/** Services whose first start marks a stage of the boot, shown in boot order. */
const char *const kMilestones[] = {
    "ueventd", "logd", "servicemanager", "hwservicemanager", "vold",
    "zygote", "surfaceflinger", "bootanim", "adbd",
};

void walk(const QAbstractItemModel *model, const QModelIndex &parent,
          const std::function<void(const QModelIndex &)> &visit)
{
    const int rows = model->rowCount(parent);
    for (int row = 0; row < rows; ++row) {
        const QModelIndex index = model->index(row, 0, parent);
        visit(index);
        walk(model, index, visit);
    }
}

QString eventName(Kind kind)
{
    switch (kind) {
    case Kind::Started:       return QObject::tr("started");
    case Kind::Exited:        return QObject::tr("exited");
    case Kind::Signaled:      return QObject::tr("killed by signal");
    case Kind::StopRequested: return QObject::tr("stop requested");
    case Kind::Killed:        return QObject::tr("killed by AM");
    case Kind::Died:          return QObject::tr("died");
    case Kind::JavaCrash:     return QObject::tr("Java crash");
    case Kind::NativeCrash:   return QObject::tr("native crash");
    case Kind::Anr:           return QObject::tr("ANR");
    case Kind::CrashLoop:     return QObject::tr("crash loop");
    case Kind::Restarted:     return QObject::tr("restarted");
    }
    return QString();
}

QString sourceName(Source source)
{
    switch (source) {
    case Source::Dmesg:    return QObject::tr("kernel log");
    case Source::Events:   return QObject::tr("logcat events");
    case Source::Crash:    return QObject::tr("logcat crash");
    case Source::Observed: return QObject::tr("refresh");
    }
    return QString();
}

/**
 * The name killall knows the process by. Usually its name; but a shell
 * script runs as "sh /path/script", and toybox killall matches the script's
 * name — "killall sh" would hit every shell on the device.
 */
QString killallName(const ProcessNode &node)
{
    const QStringList argv = node.info.args.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (argv.size() >= 2 && !argv.at(1).startsWith(QLatin1Char('-'))) {
        const QString shell = argv.at(0).section(QLatin1Char('/'), -1);
        if (shell == QLatin1String("sh") || shell == QLatin1String("mksh")
            || shell == QLatin1String("bash"))
            return argv.at(1).section(QLatin1Char('/'), -1);
    }
    return node.info.name;
}

QStringList sortedPids(const ProcessNode &node)
{
    QList<int> pids(node.pidsSeen.cbegin(), node.pidsSeen.cend());
    if (node.info.pid > 0 && !pids.contains(node.info.pid))
        pids.append(node.info.pid);
    std::sort(pids.begin(), pids.end());
    QStringList text;
    for (int pid : std::as_const(pids))
        text << QString::number(pid);
    return text;
}

/** When init first started the milestone services, in that order. */
QVector<QPair<qint64, QString>> bootMilestones(const ProcessSnapshot &snapshot)
{
    QVector<QPair<qint64, QString>> stages;
    for (const char *name : kMilestones) {
        const auto it = snapshot.services.constFind(QLatin1String(name));
        if (it != snapshot.services.cend() && it->firstStartMs >= 0)
            stages.append({it->firstStartMs, it->name});
    }
    std::sort(stages.begin(), stages.end());
    return stages;
}

/** Mark a label as a warning or not; the theme sheet colours it. */
void setWarningState(QLabel *label, bool warning)
{
    const QString state = warning ? QStringLiteral("warning") : QString();
    if (label->property("state").toString() == state)
        return;
    label->setProperty("state", state);
    label->style()->unpolish(label);
    label->style()->polish(label);
}

} // namespace

ProcessTreeController::ProcessTreeController(QWidget *page, QStatusBar *statusBar, QObject *parent)
    : QObject(parent)
    , m_page(page)
    , m_statusBar(statusBar)
{
    m_monitor = new ProcessMonitor(this);
    m_model   = new ProcessTreeModel(this);
    m_filter  = new ProcessTreeFilter(this);
    m_filter->setSourceModel(m_model);
}

void ProcessTreeController::setup()
{
    buildUi();

    connect(m_monitor, &ProcessMonitor::refreshStarted, this, &ProcessTreeController::onRefreshStarted);
    connect(m_monitor, &ProcessMonitor::updated,        this, &ProcessTreeController::onUpdated);
    connect(m_monitor, &ProcessMonitor::failed,         this, &ProcessTreeController::onFailed);
    connect(m_monitor, &ProcessMonitor::cleared,        this, &ProcessTreeController::onCleared);
    connect(m_monitor, &ProcessMonitor::killFinished,   this, &ProcessTreeController::onKillFinished);
    connect(m_monitor, &ProcessMonitor::detailsLoaded,  this, &ProcessTreeController::onDetailsLoaded);
    connect(m_monitor, &ProcessMonitor::deviceFileSaved, this,
            [this](const QString &localPath, bool ok, const QString &error) {
        m_statusBar->showMessage(ok ? tr("Processes: saved %1").arg(QDir::toNativeSeparators(localPath))
                                    : tr("Processes: could not save %1 — %2")
                                          .arg(QDir::toNativeSeparators(localPath), error),
                                 kNotifyMs);
    });
    connect(m_details, &ProcessDetailsPanel::reloadRequested, this, [this]() { scheduleDetails(true); });
    connect(m_details, &ProcessDetailsPanel::saveFileRequested, this, &ProcessTreeController::saveDeviceFile);
    connect(m_monitor, &ProcessMonitor::deviceRebooted, this, [this]() {
        // Everything from now on is news about the new boot, not the old one.
        m_lastCounts.clear();
        m_haveBaseline = false;
        m_statusBar->showMessage(tr("Processes: the device rebooted — counting starts again"), kNotifyMs);
    });

    updateSummary();
    updateIssuesButton();
    updateDetails();
}

void ProcessTreeController::buildUi()
{
    using namespace UiComponents;

    m_page->setObjectName(QStringLiteral("processesPage"));
    auto *layout = new QVBoxLayout(m_page);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(6);

    // ── Toolbar ──────────────────────────────────────────────────────────────
    auto *toolbar = new QWidget(m_page);
    toolbar->setObjectName(QStringLiteral("processesToolbar"));
    auto *bar = new QHBoxLayout(toolbar);
    bar->setContentsMargins(10, 6, 10, 6);
    bar->setSpacing(8);

    auto *title = new QLabel(tr("Processes"), toolbar);
    title->setObjectName(QStringLiteral("lblProcessesTitle"));

    // Tree | Timeline: two views of the same reading.
    m_btnTree = Button::make(tr("Tree"), ButtonVariant::Secondary, toolbar, ButtonSize::Small);
    m_btnTree->setObjectName(QStringLiteral("btnProcessesTree"));
    m_btnTree->setCheckable(true);
    m_btnTree->setToolTip(tr("Who started whom: each process under its parent"));
    m_btnTimeline = Button::make(tr("Timeline"), ButtonVariant::Secondary, toolbar, ButtonSize::Small);
    m_btnTimeline->setObjectName(QStringLiteral("btnProcessesTimeline"));
    m_btnTimeline->setCheckable(true);
    m_btnTimeline->setToolTip(tr("When: every process as a bar from its start, in boot order,\n"
                                 "with the boot milestones and the time before adbd shaded"));
    auto *views = new QButtonGroup(toolbar);
    views->setExclusive(true);
    views->addButton(m_btnTree);
    views->addButton(m_btnTimeline);

    m_btnRefresh = Button::make(tr("Refresh"), ButtonVariant::Primary, toolbar, ButtonSize::Small);
    m_btnRefresh->setObjectName(QStringLiteral("btnProcessesRefresh"));
    m_btnRefresh->setIcon(QIcon(QStringLiteral(":/icons/refresh.svg")));
    m_btnRefresh->setToolTip(tr("Read the process tree again (F5) — after installing an app,\n"
                                "killing a process or rebooting"));

    m_btnLive = Button::make(tr("● Live"), ButtonVariant::Secondary, toolbar, ButtonSize::Small);
    m_btnLive->setObjectName(QStringLiteral("btnProcessesLive"));
    m_btnLive->setCheckable(true);
    m_btnLive->setToolTip(tr("Refresh every %1 s and report new crashes and restarts in the\n"
                             "status bar, whichever tab is open")
                              .arg(ProcessMonitor::kLiveIntervalMs / 1000));

    m_search = Input::search(tr("Search name, service or PID   (a | b)"), toolbar, InputSize::Small);
    m_search->setObjectName(QStringLiteral("txtProcessSearch"));
    m_search->setMinimumWidth(280);
    m_search->setClearButtonEnabled(true);
    m_search->setToolTip(tr("Matches the process name, the init service and the command line.\n"
                            "A number matches any pid the process had this boot, so a pid from\n"
                            "an old log line still finds its process. \"a | b\" finds either.\n"
                            "Enter: next match · Esc: clear"));

    m_matchLabel = new QLabel(toolbar);
    m_matchLabel->setObjectName(QStringLiteral("lblProcessMatches"));

    m_chkKernel = new QCheckBox(tr("Kernel threads"), toolbar);
    m_chkKernel->setToolTip(tr("Show kthreadd (pid 2) and the kernel threads under it"));

    m_btnIssues = Button::make(tr("⚠ Issues"), ButtonVariant::Secondary, toolbar, ButtonSize::Small);
    m_btnIssues->setObjectName(QStringLiteral("btnProcessesIssues"));
    m_btnIssues->setCheckable(true);
    m_btnIssues->setToolTip(tr("Show only processes that crashed, hit an ANR, failed,\n"
                               "or were restarted"));

    m_btnExpand   = Button::make(tr("Expand all"), ButtonVariant::Ghost, toolbar, ButtonSize::Small);
    m_btnCollapse = Button::make(tr("Collapse all"), ButtonVariant::Ghost, toolbar, ButtonSize::Small);
    auto *btnExpand   = m_btnExpand;
    auto *btnCollapse = m_btnCollapse;
    m_btnFitBoot = Button::make(tr("Boot"), ButtonVariant::Ghost, toolbar, ButtonSize::Small);
    m_btnFitBoot->setToolTip(tr("Frame the boot: from power-on to the last early start.\n"
                                "Ctrl+wheel zooms, Shift+wheel pans."));
    m_btnFitAll = Button::make(tr("All"), ButtonVariant::Ghost, toolbar, ButtonSize::Small);
    m_btnFitAll->setToolTip(tr("Frame everything from boot to now"));

    bar->addWidget(title);
    bar->addSpacing(4);
    bar->addWidget(m_btnTree);
    bar->addWidget(m_btnTimeline);
    bar->addSpacing(8);
    bar->addWidget(m_btnRefresh);
    bar->addWidget(m_btnLive);
    bar->addSpacing(12);
    bar->addWidget(m_search);
    bar->addWidget(m_matchLabel);
    bar->addStretch(1);
    bar->addWidget(m_chkKernel);
    bar->addWidget(m_btnIssues);
    bar->addWidget(btnExpand);
    bar->addWidget(btnCollapse);
    bar->addWidget(m_btnFitBoot);
    bar->addWidget(m_btnFitAll);
    layout->addWidget(toolbar);

    // ── What was read, and how far back the logs reach ───────────────────────
    // Ignored width: a long line is cut off rather than widening the window.
    m_summary = new QLabel(m_page);
    m_summary->setObjectName(QStringLiteral("lblProcessSummary"));
    m_summary->setTextFormat(Qt::PlainText);
    m_summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    m_bootLine = new QLabel(m_page);
    m_bootLine->setObjectName(QStringLiteral("lblProcessBoot"));
    m_bootLine->setTextFormat(Qt::PlainText);
    m_bootLine->setToolTip(tr("When init first started these services (ro.boottime.*).\n"
                              "Sort the tree by Started to see every process in boot order."));
    m_coverage = new QLabel(m_page);
    m_coverage->setObjectName(QStringLiteral("lblProcessCoverage"));
    m_coverage->setTextFormat(Qt::PlainText);
    m_coverage->setToolTip(tr(
        "Running processes: /proc/<pid>/stat keeps every start time, so these are\n"
        "exact even for processes that started long before adbd.\n\n"
        "History (exits, crashes, how often something restarted) comes from logs\n"
        "that keep only their newest lines:\n"
        "  • kernel log — init's \"starting service\" and \"exited\" lines; needs adb root.\n"
        "    Read soon after boot to cover all of it. printk.devkmsg=on on the kernel\n"
        "    command line keeps init's lines from being rate-limited.\n"
        "  • logcat events and crash buffers — app starts, deaths, crashes and ANRs.\n"
        "  • ro.boottime.<service> — still shows a restart after the logs are gone.\n"
        "  • Live — catches every new restart from the moment it is on."));
    m_bootLine->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *summaryRow = new QHBoxLayout;
    summaryRow->setSpacing(16);
    summaryRow->addWidget(m_summary, 1);
    summaryRow->addWidget(m_coverage, 0, Qt::AlignRight);
    layout->addLayout(summaryRow);
    layout->addWidget(m_bootLine);

    // ── Tree and details ─────────────────────────────────────────────────────
    m_splitter = new QSplitter(Qt::Vertical, m_page);
    m_splitter->setObjectName(QStringLiteral("splitterProcesses"));
    m_splitter->setChildrenCollapsible(false);

    m_stack = new QStackedWidget(m_splitter);
    m_view = new QTreeView(m_stack);
    m_view->setObjectName(QStringLiteral("processTreeView"));
    m_view->setModel(m_filter);
    m_view->setUniformRowHeights(true);
    m_view->setAlternatingRowColors(true);
    m_view->setSelectionMode(QAbstractItemView::SingleSelection);
    m_view->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_view->setAllColumnsShowFocus(true);
    m_view->setContextMenuPolicy(Qt::CustomContextMenu);
    m_view->setIndentation(18);
    m_view->setSortingEnabled(true);
    m_view->sortByColumn(Model::StartedColumn, Qt::AscendingOrder);

    QHeaderView *header = m_view->header();
    header->setStretchLastSection(true);
    header->setSectionsMovable(true);
    m_view->setColumnWidth(Model::NameColumn,     360);
    m_view->setColumnWidth(Model::PidColumn,      70);
    m_view->setColumnWidth(Model::ServiceColumn,  220);
    m_view->setColumnWidth(Model::StartedColumn,  90);
    m_view->setColumnWidth(Model::RestartsColumn, 70);
    m_view->setColumnWidth(Model::CrashesColumn,  120);
    m_view->setColumnWidth(Model::StateColumn,    90);
    m_view->setColumnWidth(Model::UserColumn,     100);

    m_timeline = new ProcessTimelineView(m_stack);
    m_stack->addWidget(m_view);
    m_stack->addWidget(m_timeline);

    m_details = new ProcessDetailsPanel(m_splitter);

    m_splitter->addWidget(m_stack);
    m_splitter->addWidget(m_details);
    m_splitter->setStretchFactor(0, 3);
    m_splitter->setStretchFactor(1, 1);
    m_splitter->setSizes({520, 340});
    layout->addWidget(m_splitter, 1);

    // ── Remembered layout ────────────────────────────────────────────────────
    QSettings settings;
    const QByteArray splitterState = settings.value(QLatin1String(kSplitterKey)).toByteArray();
    if (!splitterState.isEmpty())
        m_splitter->restoreState(splitterState);
    const QByteArray headerState = settings.value(QLatin1String(kHeaderKey)).toByteArray();
    if (!headerState.isEmpty())
        header->restoreState(headerState);
    const bool showKernel = settings.value(QLatin1String(kKernelKey), false).toBool();
    m_chkKernel->setChecked(showKernel);
    m_filter->setShowKernelThreads(showKernel);
    setTimelineShown(settings.value(QLatin1String(kTimelineKey), false).toBool());

    connect(m_btnTree, &QPushButton::clicked, this, [this]() { setTimelineShown(false); });
    connect(m_btnTimeline, &QPushButton::clicked, this, [this]() { setTimelineShown(true); });
    connect(m_btnFitBoot, &QPushButton::clicked, m_timeline, &ProcessTimelineView::fitBoot);
    connect(m_btnFitAll, &QPushButton::clicked, m_timeline, &ProcessTimelineView::fitAll);
    // A row picked on the timeline is the tree's current row too: one details pane.
    connect(m_timeline, &ProcessTimelineView::rowActivated, this, [this](const QString &key) {
        const QModelIndex index = proxyIndexForKey(key);
        if (index.isValid())
            m_view->setCurrentIndex(index);
    });
    connect(m_timeline, &ProcessTimelineView::rowContextMenuRequested, this,
            [this](const QString &key, const QPoint &globalPos) {
        const QModelIndex index = proxyIndexForKey(key);
        if (const ProcessNode *node = index.isValid() ? m_model->node(m_filter->mapToSource(index))
                                                      : nullptr)
            showProcessMenu(*node, globalPos);
    });

    connect(m_splitter, &QSplitter::splitterMoved, this, [this]() {
        QSettings().setValue(QLatin1String(kSplitterKey), m_splitter->saveState());
    });
    auto saveHeader = [this]() {
        QSettings().setValue(QLatin1String(kHeaderKey), m_view->header()->saveState());
    };
    connect(header, &QHeaderView::sectionResized,        this, saveHeader);
    connect(header, &QHeaderView::sectionMoved,          this, saveHeader);
    connect(header, &QHeaderView::sortIndicatorChanged,  this, saveHeader);

    // ── Actions ──────────────────────────────────────────────────────────────
    connect(m_btnRefresh, &QPushButton::clicked, this, &ProcessTreeController::refresh);
    auto *refreshKey = new QShortcut(QKeySequence::Refresh, m_page);
    refreshKey->setContext(Qt::WidgetWithChildrenShortcut);
    connect(refreshKey, &QShortcut::activated, this, &ProcessTreeController::refresh);

    connect(m_btnLive, &QPushButton::toggled, this, [this](bool on) {
        m_monitor->setLive(on && !m_monitor->device().isEmpty());
        m_statusBar->showMessage(on ? tr("Processes: live — refreshing every %1 s")
                                          .arg(ProcessMonitor::kLiveIntervalMs / 1000)
                                    : tr("Processes: live off"), 3000);
        updateSummary();
    });

    // Arrowing through the tree reads only the row it stops on.
    m_detailsTimer = new QTimer(this);
    m_detailsTimer->setSingleShot(true);
    m_detailsTimer->setInterval(kDetailsDelayMs);
    connect(m_detailsTimer, &QTimer::timeout, this, &ProcessTreeController::loadDetails);

    m_searchDebounce = new QTimer(this);
    m_searchDebounce->setSingleShot(true);
    m_searchDebounce->setInterval(kSearchDebounceMs);
    connect(m_searchDebounce, &QTimer::timeout, this, &ProcessTreeController::applySearch);
    connect(m_search, &QLineEdit::textChanged, this, &ProcessTreeController::onSearchEdited);
    connect(m_search, &QLineEdit::returnPressed, this, [this]() {
        if (m_searchDebounce->isActive()) {
            m_searchDebounce->stop();
            applySearch();   // selects the first match
        } else {
            selectMatch(+1);
        }
    });
    auto *clearSearch = new QShortcut(QKeySequence(Qt::Key_Escape), m_search);
    clearSearch->setContext(Qt::WidgetShortcut);
    connect(clearSearch, &QShortcut::activated, m_search, &QLineEdit::clear);

    connect(m_chkKernel, &QCheckBox::toggled, this, [this](bool on) {
        m_filter->setShowKernelThreads(on);
        QSettings().setValue(QLatin1String(kKernelKey), on);
        applyExpansion();
        updateSummary();
        updateTimeline();
    });
    connect(m_btnIssues, &QPushButton::toggled, this, [this](bool on) {
        m_filter->setIssuesOnly(on);
        applyExpansion();
        updateIssuesButton();
        updateTimeline();
    });
    connect(btnExpand, &QPushButton::clicked, this, [this]() {
        m_collapsedKeys.clear();
        m_restoring = true;
        m_view->expandAll();
        m_restoring = false;
    });
    connect(btnCollapse, &QPushButton::clicked, this, [this]() {
        m_restoring = true;
        m_view->collapseAll();
        walk(m_filter, QModelIndex(), [this](const QModelIndex &index) {
            if (m_filter->hasChildren(index))
                m_collapsedKeys.insert(index.data(Model::KeyRole).toString());
        });
        m_restoring = false;
    });

    // The user's own expanding and collapsing survives refreshes.
    connect(m_view, &QTreeView::expanded, this, [this](const QModelIndex &index) {
        if (!m_restoring)
            m_collapsedKeys.remove(index.data(Model::KeyRole).toString());
    });
    connect(m_view, &QTreeView::collapsed, this, [this](const QModelIndex &index) {
        if (!m_restoring)
            m_collapsedKeys.insert(index.data(Model::KeyRole).toString());
    });

    connect(m_view->selectionModel(), &QItemSelectionModel::currentChanged,
            this, &ProcessTreeController::updateDetails);
    connect(m_view->selectionModel(), &QItemSelectionModel::currentChanged,
            this, [this](const QModelIndex &current) {
        m_timeline->setSelectedKey(current.data(Model::KeyRole).toString());
    });
    connect(m_view, &QTreeView::customContextMenuRequested,
            this, &ProcessTreeController::showContextMenu);

    auto *copyAction = new QAction(tr("Copy row"), m_view);
    copyAction->setShortcut(QKeySequence::Copy);
    copyAction->setShortcutContext(Qt::WidgetShortcut);
    m_view->addAction(copyAction);
    connect(copyAction, &QAction::triggered, this, &ProcessTreeController::copySelectedRow);
}

// ── Device and refresh ──────────────────────────────────────────────────────

void ProcessTreeController::setDevice(const QString &serial)
{
    if (serial == m_monitor->device())
        return;
    m_monitor->setDevice(serial);
    if (serial.isEmpty()) {
        m_monitor->setLive(false);
        return;
    }
    if (m_btnLive->isChecked())
        m_monitor->setLive(true);
    else if (m_page->isVisible())
        m_monitor->refresh();
}

void ProcessTreeController::activate()
{
    if (!m_monitor->device().isEmpty() && !m_monitor->hasData() && !m_monitor->isBusy())
        m_monitor->refresh();
}

void ProcessTreeController::refresh()
{
    if (m_monitor->device().isEmpty()) {
        m_statusBar->showMessage(tr("No device selected"), 3000);
        return;
    }
    m_monitor->refresh();
}

// ── Timeline ────────────────────────────────────────────────────────────────

void ProcessTreeController::setTimelineShown(bool timeline)
{
    m_stack->setCurrentWidget(timeline ? static_cast<QWidget *>(m_timeline) : m_view);
    m_btnTree->setChecked(!timeline);
    m_btnTimeline->setChecked(timeline);
    // Folding belongs to the tree, framing to the timeline.
    m_btnExpand->setVisible(!timeline);
    m_btnCollapse->setVisible(!timeline);
    m_btnFitBoot->setVisible(timeline);
    m_btnFitAll->setVisible(timeline);
    QSettings().setValue(QLatin1String(kTimelineKey), timeline);
    if (timeline)
        updateTimeline();
}

void ProcessTreeController::updateTimeline()
{
    using Timeline = ProcessTimelineView;
    if (m_stack->currentWidget() != m_timeline)
        return;   // filled when it is shown

    QHash<int, QString> nameByPid;
    for (const ProcessNode &node : m_monitor->nodes()) {
        if (!node.notRunning)
            nameByPid.insert(node.info.pid, node.info.name);
    }

    QVector<Timeline::Row> rows;
    walk(m_filter, QModelIndex(), [&](const QModelIndex &index) {
        const QModelIndex source = m_filter->mapToSource(index);
        const ProcessNode *node = m_model->node(source);
        if (!node)
            return;   // the "Not running" group
        // The tree keeps a match's ancestors for context; they are not results.
        if (m_filter->isSearchActive() && !m_filter->matchesSearch(source))
            return;
        if (m_filter->issuesOnly() && !node->issue)
            return;

        Timeline::Row row;
        row.key          = node->key();
        row.name         = node->info.name;
        row.pid          = node->info.pid;
        row.notRunning   = node->notRunning;
        row.startMs      = node->notRunning ? -1 : node->info.startMs;
        row.firstStartMs = node->firstStartMs;
        row.kind = node->info.kernelThread ? Timeline::RowKind::Kernel
                 : !node->service.isEmpty() ? Timeline::RowKind::Service
                 : nameByPid.value(node->info.ppid).contains(QLatin1String("zygote"))
                       ? Timeline::RowKind::App
                       : Timeline::RowKind::Other;
        const bool severe = node->crashes > 0 || node->anrs > 0 || node->failures > 0
                         || node->crashLoop || node->serviceState == QLatin1String("restarting");
        row.severity = !node->issue ? 0 : severe ? 2 : 1;

        for (const ProcessEvent &e : node->events) {
            if (e.bootMs < 0)
                continue;
            Timeline::Mark mark;
            mark.ms = e.bootMs;
            switch (e.kind) {
            case Kind::Started:     mark.kind = Timeline::MarkKind::Start;   break;
            case Kind::Restarted:   mark.kind = Timeline::MarkKind::Restart; break;
            case Kind::JavaCrash:
            case Kind::NativeCrash:
            case Kind::CrashLoop:   mark.kind = Timeline::MarkKind::Crash;   break;
            case Kind::Anr:         mark.kind = Timeline::MarkKind::Anr;     break;
            case Kind::Signaled:
                mark.kind = ProcessSnapshotParser::isCrashSignal(e.code) ? Timeline::MarkKind::Crash
                                                                         : Timeline::MarkKind::Exit;
                break;
            case Kind::Exited:
            case Kind::Died:
            case Kind::Killed:      mark.kind = Timeline::MarkKind::Exit;    break;
            case Kind::StopRequested:
                continue;
            }
            row.marks.append(mark);
        }

        QStringList tip;
        tip << (node->info.pid > 0 ? QStringLiteral("%1  (pid %2)").arg(node->info.name).arg(node->info.pid)
                                   : node->info.name);
        if (!node->service.isEmpty())
            tip << tr("service %1 — %2").arg(node->service, node->serviceState);
        if (row.startMs >= 0)
            tip << tr("started %1 after boot   (%2)")
                       .arg(Model::formatBootTime(row.startMs), clockTime(row.startMs));
        if (node->firstStartMs >= 0 && row.startMs - node->firstStartMs > ProcessTreeBuilder::kRestartEvidenceMs)
            tip << tr("first started %1 after boot — restarted since")
                       .arg(Model::formatBootTime(node->firstStartMs));
        if (node->notRunning)
            tip << tr("not running now");
        if (node->restarts + node->crashes + node->anrs + node->failures > 0)
            tip << tr("restarts %1%2 · crashes %3 · ANRs %4 · failed exits %5")
                       .arg(node->restartsAtLeast ? QStringLiteral("≥") : QString())
                       .arg(node->restarts).arg(node->crashes).arg(node->anrs).arg(node->failures);
        row.tooltip = tip.join(QLatin1Char('\n'));
        rows.append(row);
    });

    // Boot order; the gone ones after, by their first trace.
    auto when = [](const Timeline::Row &row) {
        if (!row.notRunning)
            return row.startMs;
        qint64 first = std::numeric_limits<qint64>::max();
        for (const Timeline::Mark &m : row.marks)
            first = qMin(first, m.ms);
        return first;
    };
    std::stable_sort(rows.begin(), rows.end(),
                     [&when](const Timeline::Row &a, const Timeline::Row &b) {
        if (a.notRunning != b.notRunning)
            return !a.notRunning;
        const qint64 ta = when(a), tb = when(b);
        return ta != tb ? ta < tb : a.pid < b.pid;
    });

    QVector<Timeline::Milestone> milestones;
    for (const auto &stage : bootMilestones(m_monitor->snapshot()))
        milestones.append({stage.first, stage.second});

    m_timeline->setData(std::move(rows), std::move(milestones),
                        qMax<qint64>(0, m_monitor->snapshot().uptimeMs));
    m_timeline->setSelectedKey(m_view->currentIndex().data(Model::KeyRole).toString());
}

void ProcessTreeController::onRefreshStarted()
{
    ++m_refreshSerial;
    m_busy = true;
    updateSummary();
}

void ProcessTreeController::onUpdated()
{
    m_busy = false;
    m_lastError.clear();
    m_readAt = QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));

    const QString selectedKey = m_view->currentIndex().data(Model::KeyRole).toString();
    const int scrollValue = m_view->verticalScrollBar()->value();

    if (!m_defaultsApplied) {
        // kthreadd's few hundred children stay folded until asked for.
        for (const ProcessNode &node : m_monitor->nodes()) {
            if (node.info.pid == 2 && !node.notRunning)
                m_collapsedKeys.insert(node.key());
        }
        m_defaultsApplied = true;
    }

    m_model->setNodes(m_monitor->nodes());
    restoreViewState(selectedKey, scrollValue);
    updateTimeline();

    updateSummary();
    updateIssuesButton();
    updateDetails();
    if (m_filter->isSearchActive()) {
        const int matches = int(searchMatches().size());
        m_matchLabel->setText(matches == 0 ? tr("no match")
                              : matches == 1 ? tr("1 match") : tr("%1 matches").arg(matches));
    }
    reportNewIssues();
    reportKillOutcome();   // after: it is the news the user is waiting for
}

void ProcessTreeController::onFailed(const QString &error)
{
    m_busy = false;
    m_lastError = error.trimmed().isEmpty() ? tr("no answer from the device") : error.trimmed();
    if (!m_monitor->hasData())
        updateSummary();
    m_statusBar->showMessage(tr("Processes: could not read %1 — %2")
                                 .arg(m_monitor->device(), m_lastError), 5000);
}

void ProcessTreeController::onCleared()
{
    m_busy = false;
    m_lastError.clear();
    m_pendingKill = PendingKill();
    m_lastCounts.clear();
    m_haveBaseline = false;
    m_detailsIdentity.clear();
    m_detailsTimer->stop();
    m_details->clearDetails(QString());
    m_model->clear();
    updateTimeline();
    updateSummary();
    updateIssuesButton();
    updateDetails();
}

// ── Search ──────────────────────────────────────────────────────────────────

void ProcessTreeController::onSearchEdited()
{
    m_searchDebounce->start();
}

void ProcessTreeController::applySearch()
{
    m_filter->setSearchText(m_search->text());
    applyExpansion();
    updateTimeline();
    if (!m_filter->isSearchActive()) {
        m_matchLabel->clear();
        return;
    }
    const QList<QModelIndex> matches = searchMatches();
    if (matches.isEmpty()) {
        m_matchLabel->setText(tr("no match"));
        return;
    }
    m_matchLabel->setText(matches.size() == 1 ? tr("1 match") : tr("%1 matches").arg(matches.size()));
    m_view->setCurrentIndex(matches.first());
    m_view->scrollTo(matches.first(), QAbstractItemView::PositionAtCenter);
}

QList<QModelIndex> ProcessTreeController::searchMatches() const
{
    QList<QModelIndex> matches;
    if (!m_filter->isSearchActive())
        return matches;
    walk(m_filter, QModelIndex(), [this, &matches](const QModelIndex &index) {
        if (m_filter->matchesSearch(m_filter->mapToSource(index)))
            matches.append(index);
    });
    return matches;
}

void ProcessTreeController::selectMatch(int step)
{
    const QList<QModelIndex> matches = searchMatches();
    if (matches.isEmpty())
        return;
    const int at = int(matches.indexOf(m_view->currentIndex().siblingAtColumn(0)));
    const int count = int(matches.size());
    const int next = at < 0 ? (step > 0 ? 0 : count - 1) : (at + step + count) % count;
    m_view->setCurrentIndex(matches.at(next));
    m_view->scrollTo(matches.at(next), QAbstractItemView::PositionAtCenter);
    m_matchLabel->setText(tr("%1 of %2").arg(next + 1).arg(count));
}

// ── View state ──────────────────────────────────────────────────────────────

void ProcessTreeController::applyExpansion()
{
    const bool wasRestoring = m_restoring;
    m_restoring = true;
    m_view->expandAll();
    // While searching or showing issues, every match has to be in sight.
    if (!m_filter->isSearchActive() && !m_filter->issuesOnly() && !m_collapsedKeys.isEmpty()) {
        walk(m_filter, QModelIndex(), [this](const QModelIndex &index) {
            if (m_collapsedKeys.contains(index.data(Model::KeyRole).toString()))
                m_view->collapse(index);
        });
    }
    m_restoring = wasRestoring;
}

void ProcessTreeController::restoreViewState(const QString &selectedKey, int scrollValue)
{
    m_restoring = true;
    applyExpansion();
    if (!selectedKey.isEmpty()) {
        const QModelIndex index = proxyIndexForKey(selectedKey);
        if (index.isValid())
            m_view->selectionModel()->setCurrentIndex(
                index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }
    m_view->verticalScrollBar()->setValue(scrollValue);
    m_restoring = false;
}

QModelIndex ProcessTreeController::proxyIndexForKey(const QString &key) const
{
    QModelIndex found;
    walk(m_filter, QModelIndex(), [&key, &found](const QModelIndex &index) {
        if (!found.isValid() && index.data(Model::KeyRole).toString() == key)
            found = index;
    });
    return found;
}

// ── Summary and details ─────────────────────────────────────────────────────

void ProcessTreeController::updateSummary()
{
    const QString device = m_monitor->device();
    if (device.isEmpty()) {
        m_summary->setText(tr("No device selected."));
        m_bootLine->clear();
        m_coverage->clear();
        return;
    }
    if (!m_monitor->hasData()) {
        if (m_busy)
            m_summary->setText(tr("Reading the process tree of %1…").arg(device));
        else if (!m_lastError.isEmpty())
            m_summary->setText(tr("Could not read the process tree of %1: %2").arg(device, m_lastError));
        else
            m_summary->setText(tr("Press Refresh (F5) to read the process tree of %1.").arg(device));
        m_bootLine->clear();
        m_coverage->clear();
        return;
    }

    const ProcessSnapshot &snapshot = m_monitor->snapshot();
    int processes = 0, kernelThreads = 0;
    for (const ProcessNode &node : m_monitor->nodes()) {
        if (node.notRunning)
            continue;
        if (node.info.kernelThread)
            ++kernelThreads;
        else
            ++processes;
    }
    int services = 0;
    for (const ServiceInfo &service : snapshot.services) {
        if (service.state == QLatin1String("running"))
            ++services;
    }
    QString text = tr("%1 processes · %2 services running · %3 kernel threads%4 · up %5 · read at %6")
                       .arg(processes).arg(services).arg(kernelThreads)
                       .arg(m_chkKernel->isChecked() ? QString() : tr(" (hidden)"))
                       .arg(Model::formatBootTime(snapshot.uptimeMs), m_readAt);
    if (m_monitor->isLive())
        text += tr(" · live");
    if (m_busy)
        text += tr(" · reading…");
    m_summary->setText(text);

    // Boot milestones, in the order init reached them.
    const QVector<QPair<qint64, QString>> stages = bootMilestones(snapshot);
    QStringList steps;
    for (const auto &stage : std::as_const(stages))
        steps << QStringLiteral("%1 %2").arg(stage.second, Model::formatBootTime(stage.first));
    m_bootLine->setText(steps.isEmpty() ? QString() : tr("Boot:  ") + steps.join(QStringLiteral("  →  ")));

    // How far back the history reaches.
    QStringList notes;
    bool incomplete = false;
    if (!snapshot.dmesgReadable) {
        notes << tr("kernel log not readable (adb root needed)");
        incomplete = true;
    } else if (snapshot.dmesgFromMs > kWholeBootMs) {
        notes << tr("kernel log only from %1 after boot").arg(Model::formatBootTime(snapshot.dmesgFromMs));
        incomplete = true;
    } else {
        notes << tr("kernel log covers the whole boot");
    }
    if (snapshot.dmesgSuppressed > 0) {
        notes << tr("%1 init lines lost to printk rate limiting").arg(snapshot.dmesgSuppressed);
        incomplete = true;
    }
    if (snapshot.eventsFromMs >= 0)
        notes << tr("app events since %1").arg(clockTime(snapshot.eventsFromMs));
    m_coverage->setText(notes.join(QStringLiteral(" · ")));
    setWarningState(m_coverage, incomplete);
}

void ProcessTreeController::updateIssuesButton()
{
    const int issues = m_model->issueCount();
    m_btnIssues->setText(issues > 0 ? tr("⚠ Issues (%1)").arg(issues) : tr("⚠ Issues"));
    m_btnIssues->setEnabled(issues > 0 || m_btnIssues->isChecked());
}

const ProcessNode *ProcessTreeController::currentNode() const
{
    const QModelIndex current = m_view->currentIndex();
    return current.isValid() ? m_model->node(m_filter->mapToSource(current)) : nullptr;
}

void ProcessTreeController::updateDetails()
{
    const ProcessNode *node = currentNode();
    // Live refreshes rewrite the same text; the pane keeps the reader's place.
    m_details->setOverview(node ? describe(*node) : legend());
    scheduleDetails(false);
}

void ProcessTreeController::scheduleDetails(bool force)
{
    const ProcessNode *node = currentNode();
    if (!node || m_monitor->device().isEmpty()) {
        m_detailsTimer->stop();
        if (!m_detailsIdentity.isEmpty() || force) {
            m_detailsIdentity.clear();
            m_details->clearDetails(QString());
        }
        return;
    }
    // Live refreshes keep the selection: read again only for another process,
    // or the same one under a new pid (it restarted), or when asked.
    const QString identity = node->key() + QLatin1Char('#')
                           + QString::number(node->notRunning ? 0 : node->info.pid);
    if (identity == m_detailsIdentity && !force)
        return;
    m_detailsIdentity = identity;
    m_details->setLoading(node->info.name);
    if (force)
        loadDetails();
    else
        m_detailsTimer->start();
}

void ProcessTreeController::loadDetails()
{
    const ProcessNode *node = currentNode();
    if (!node)
        return;
    m_monitor->loadDetails(detailsRequest(*node));
}

ProcessDetailsRequest ProcessTreeController::detailsRequest(const ProcessNode &node) const
{
    ProcessDetailsRequest request;
    request.key          = node.key();
    request.pid          = node.notRunning ? 0 : node.info.pid;
    request.name         = node.info.name;
    request.args         = node.info.args;
    request.label        = node.info.label;
    request.kernelThread = node.info.kernelThread;
    request.pids         = node.pidsSeen;
    if (node.info.pid > 0)
        request.pids.insert(node.info.pid);

    // Its name as a thread name: the kernel keeps the first 15 characters,
    // Android the last 15 of an app's.
    auto addComm = [&request](const QString &name) {
        if (name.isEmpty())
            return;
        for (const QString &comm : {name.left(kCommLength), name.right(kCommLength)}) {
            if (!request.comms.contains(comm))
                request.comms << comm;
        }
    };
    addComm(node.info.name);
    addComm(node.info.args.section(QLatin1Char(' '), 0, 0, QString::SectionSkipEmpty)
                .section(QLatin1Char('/'), -1));

    QString parentName;
    for (const ProcessNode &other : m_monitor->nodes()) {
        if (other.notRunning)
            continue;
        if (other.info.pid == node.info.ppid)
            parentName = other.info.name;
        if (!request.label.isEmpty() && other.info.pid != node.info.pid
            && other.info.label == request.label)
            request.labelShared = true;
    }
    // ActivityManager keeps exit records of what it started.
    bool fromActivityManager = false;
    for (const ProcessEvent &e : node.events)
        fromActivityManager = fromActivityManager || e.source == Source::Events
                           || e.kind == Kind::JavaCrash;
    // system_server is zygote's child too, but ActivityManager does not record itself.
    request.app = node.service.isEmpty() && !node.info.kernelThread
               && node.info.name != QLatin1String("system_server")
               && (parentName.contains(QLatin1String("zygote")) || fromActivityManager);
    return request;
}

void ProcessTreeController::onDetailsLoaded(const ProcessDetails &details)
{
    const QString identity = details.request.key + QLatin1Char('#')
                           + QString::number(details.request.pid);
    if (identity != m_detailsIdentity)
        return;   // the selection moved on while it was read
    m_details->setDetails(details);
}

void ProcessTreeController::saveDeviceFile(const QString &devicePath)
{
    QSettings settings;
    const QString dir = settings.value(QLatin1String(kSaveDirKey), QDir::homePath()).toString();
    const QString suggested = QDir(dir).filePath(QStringLiteral("%1_%2.txt")
                                                     .arg(m_monitor->device(),
                                                          devicePath.section(QLatin1Char('/'), -1)));
    const QString path = QFileDialog::getSaveFileName(m_page, tr("Save %1").arg(devicePath), suggested,
                                                      tr("Text files (*.txt);;All files (*)"));
    if (path.isEmpty())
        return;
    settings.setValue(QLatin1String(kSaveDirKey), QFileInfo(path).absolutePath());
    m_monitor->saveDeviceFile(devicePath, path);
    m_statusBar->showMessage(tr("Processes: copying %1 from the device…").arg(devicePath), 3000);
}

QString ProcessTreeController::clockTime(qint64 bootMs) const
{
    const ProcessSnapshot &snapshot = m_monitor->snapshot();
    if (bootMs < 0 || snapshot.bootEpochMs < 0)
        return QString();
    return QDateTime::fromMSecsSinceEpoch(snapshot.bootEpochMs + bootMs, QTimeZone::utc())
        .addSecs(qint64(snapshot.utcOffsetMinutes) * 60)
        .toString(QStringLiteral("MM-dd HH:mm:ss.zzz"));
}

QString ProcessTreeController::describe(const ProcessNode &node) const
{
    QStringList lines;
    auto row = [&lines](const QString &label, const QString &value) {
        if (!value.isEmpty())
            lines << label.leftJustified(kLabelWidth) + QLatin1String("  ") + value;
    };

    // One line for who it is; the columns already say the rest of the row.
    QStringList head{node.info.name};
    if (node.notRunning)
        head << (node.info.pid > 0 ? tr("last pid %1 — not running now").arg(node.info.pid)
                                   : tr("not running now"));
    else
        head << tr("pid %1").arg(node.info.pid);
    if (!node.notRunning) {
        for (const ProcessNode &other : m_monitor->nodes()) {
            if (!other.notRunning && other.info.pid == node.info.ppid) {
                head << tr("parent %1 (%2)").arg(other.info.name).arg(other.info.pid);
                break;
            }
        }
    }
    lines << head.join(QStringLiteral("   ·   "));
    lines << QString(qMin(int(lines.last().size()), 80), QChar(0x2500));

    if (node.info.args != node.info.name)
        row(tr("Command"), node.info.args);
    if (!node.service.isEmpty())
        row(tr("Service"), node.firstStartMs >= 0
                               ? tr("%1 — %2 · first started %3 after boot (ro.boottime)")
                                     .arg(node.service, node.serviceState,
                                          Model::formatBootTime(node.firstStartMs))
                               : QStringLiteral("%1 — %2").arg(node.service, node.serviceState));
    if (!node.notRunning && node.info.startMs >= 0)
        row(tr("Started"), tr("%1 after boot   (%2)")
                               .arg(Model::formatBootTime(node.info.startMs), clockTime(node.info.startMs)));

    const QStringList pids = sortedPids(node);
    if (pids.size() > 1) {
        // A crash loop leaves dozens of pids: a few per line.
        for (int i = 0; i < pids.size(); i += kPidsPerLine) {
            const QString chunk = pids.mid(i, kPidsPerLine).join(QLatin1String(", "));
            row(i == 0 ? tr("PIDs seen") : QString(), chunk);
        }
    }
    if (node.restartsAtLeast)
        row(tr("Restarts"), tr("at least %1 — the process is younger than ro.boottime; the logs no "
                               "longer say how often").arg(node.restarts));
    if (node.crashLoop)
        row(tr("Crash loop"), tr("reported by init"));

    lines << QString();
    if (node.events.isEmpty()) {
        lines << tr("No history: nothing about this process is left in the logs on the device.");
        return lines.join(QLatin1Char('\n'));
    }
    lines << tr("History  (%1 events, oldest first)").arg(node.events.size());
    for (const ProcessEvent &e : node.events) {
        lines << QStringLiteral("  %1  %2  %3  %4  %5   [%6]")
                     .arg(Model::formatBootTime(e.bootMs).rightJustified(10),
                          clockTime(e.bootMs).leftJustified(18),
                          eventName(e.kind).leftJustified(16),
                          e.pid > 0 ? QString::number(e.pid).rightJustified(6) : QString(6, QLatin1Char(' ')),
                          e.detail,
                          sourceName(e.source));
    }
    return lines.join(QLatin1Char('\n'));
}

QString ProcessTreeController::legend() const
{
    return tr(
        "Select a process to see where it came from and what happened to it.\n"
        "Its Crash, SELinux, Runtime, RAM and Threads tabs are read from the device\n"
        "when it is selected (Read again re-reads them; Refresh and Live do not).\n"
        "\n"
        "Colours\n"
        "  red     crashed, ANR, exited with an error, or waiting for init to restart it\n"
        "  amber   restarted — a service once or more, any other process %1 times or more\n"
        "\n"
        "Where it comes from\n"
        "  /proc/<pid>/stat      start time and parent of every running process — exact even\n"
        "                        for processes that started before adbd came up\n"
        "  init properties       init.svc.* (state), init.svc_debug_pid.* (pid),\n"
        "                        ro.boottime.* (first start: older than the process = restarted)\n"
        "  kernel log            init's \"starting service\" / \"exited\" lines (adb root; only as\n"
        "                        far back as the ring buffer reaches)\n"
        "  logcat events, crash  app starts, deaths, kills, crashes and ANRs\n"
        "  refreshes             a new pid between two readings; Live reads every %2 s\n"
        "\n"
        "Kernel-log times leave out time spent in suspend; the clock times beside them\n"
        "can run early on a device that has slept.\n"
        "\n"
        "Search: name, service, command line or any pid the process had this boot;\n"
        "\"a | b\" finds either; Enter jumps to the next match.\n"
        "Right-click a process to filter the Logcat tab by its pids.")
        .arg(ProcessTreeBuilder::kAppRestartIssueThreshold)
        .arg(ProcessMonitor::kLiveIntervalMs / 1000);
}

// ── Context menu, copy, notifications ───────────────────────────────────────

void ProcessTreeController::showContextMenu(const QPoint &pos)
{
    const QModelIndex index = m_view->indexAt(pos);
    const ProcessNode *node = index.isValid() ? m_model->node(m_filter->mapToSource(index)) : nullptr;
    if (node)
        showProcessMenu(*node, m_view->viewport()->mapToGlobal(pos));
}

void ProcessTreeController::showProcessMenu(const ProcessNode node, const QPoint &globalPos)
{
    // @p node is a copy: a live refresh may replace the model's nodes while
    // the menu is open.
    const QStringList pids = sortedPids(node);
    QString name = killallName(node);
    name.replace(QLatin1Char('&'), QLatin1String("&&"));   // "&" is a menu mnemonic

    QMenu menu(m_view);
    QAction *filterOne = nullptr;
    QAction *filterAll = nullptr;
    if (node.info.pid > 0)
        filterOne = menu.addAction(tr("Filter Logcat by pid:%1").arg(node.info.pid));
    if (pids.size() > 1)
        filterAll = menu.addAction(tr("Filter Logcat by all %1 pids").arg(pids.size()));
    if (filterOne || filterAll)
        menu.addSeparator();

    // init (pid 1 and its subcontexts) and kernel threads are not for killall.
    QAction *kill      = nullptr;
    QAction *forceKill = nullptr;
    if (!node.notRunning && !node.info.kernelThread && node.info.pid > 1
        && !node.info.name.isEmpty() && node.info.name != QLatin1String("init")) {
        kill      = menu.addAction(tr("Kill  —  killall %1").arg(name));
        forceKill = menu.addAction(tr("Force kill  —  killall -9 %1").arg(name));
        menu.addSeparator();
    }

    QAction *copyName = menu.addAction(tr("Copy name"));
    QAction *copyPid  = node.info.pid > 0 ? menu.addAction(tr("Copy PID")) : nullptr;
    QAction *copyRow  = menu.addAction(tr("Copy row"));
    copyRow->setShortcut(QKeySequence::Copy);

    const QAction *chosen = menu.exec(globalPos);
    if (!chosen)
        return;
    if (chosen == filterOne)
        emit filterLogcatRequested({QString::number(node.info.pid)});
    else if (chosen == filterAll)
        emit filterLogcatRequested(pids);
    else if (chosen == kill || chosen == forceKill)
        killProcess(node, chosen == forceKill);
    else if (chosen == copyName)
        QApplication::clipboard()->setText(node.info.name);
    else if (chosen == copyPid)
        QApplication::clipboard()->setText(QString::number(node.info.pid));
    else if (chosen == copyRow)
        copySelectedRow();
}

void ProcessTreeController::killProcess(const ProcessNode &node, bool force)
{
    const QString name    = killallName(node);
    const QString device  = m_monitor->device();
    const QString command = QStringLiteral("adb shell killall %1%2")
                                .arg(force ? QStringLiteral("-9 ") : QString(), name);

    // killall goes by name: every process called that gets the signal.
    PendingKill pending;
    pending.name   = name;
    pending.device = device;
    pending.force  = force;
    for (const ProcessNode &other : m_monitor->nodes()) {
        if (!other.notRunning && !other.info.kernelThread && killallName(other) == name)
            pending.pids.insert(other.info.pid);
    }
    const int sameName = int(pending.pids.size());

    QStringList notes;
    notes << tr("Runs:  %1").arg(command);
    if (sameName > 1)
        notes << tr("%1 processes have this name; killall signals all of them.").arg(sameName);
    // Who would start it again: init for a service, ActivityManager for an app.
    QString parentName;
    for (const ProcessNode &other : m_monitor->nodes()) {
        if (!other.notRunning && other.info.pid == node.info.ppid) {
            parentName = other.info.name;
            break;
        }
    }
    if (!node.service.isEmpty())
        notes << tr("init service %1: init starts it again unless it is oneshot or disabled.")
                     .arg(node.service);
    else if (parentName.contains(QLatin1String("zygote")))
        notes << tr("An app: ActivityManager starts it again if it is persistent or still needed.");
    else
        notes << tr("Not an init service or an app: nothing starts it again unless its parent "
                    "%1 (%2) does.").arg(parentName.isEmpty() ? tr("process") : parentName)
                                    .arg(node.info.ppid);
    if (std::find(std::begin(kCoreProcesses), std::end(kCoreProcesses), name)
        != std::end(kCoreProcesses))
        notes << QString() << tr("⚠ %1 is part of the system core: killing it restarts the Android "
                                 "framework or the device, and adb may disconnect.").arg(name);
    notes << QString() << tr("The tree is read again %1 s after the kill and the status bar says\n"
                             "whether it is gone, came back with a new pid, or still runs.")
                              .arg(kRefreshAfterKillMs / 1000);

    QMessageBox box(QMessageBox::Warning, tr("Kill process"),
                    tr("Kill %1 (pid %2) on %3?").arg(name).arg(node.info.pid).arg(device),
                    QMessageBox::Yes | QMessageBox::Cancel, m_view);
    box.setInformativeText(notes.join(QLatin1Char('\n')));
    box.button(QMessageBox::Yes)->setText(force ? tr("Force kill") : tr("Kill"));
    box.setDefaultButton(QMessageBox::Cancel);
    if (box.exec() != QMessageBox::Yes)
        return;
    if (m_monitor->device() != device) {
        m_statusBar->showMessage(tr("Processes: the device changed — nothing killed"), 5000);
        return;
    }

    m_pendingKill = pending;
    m_monitor->kill(name, force);
    m_statusBar->showMessage(tr("Processes: %1 …").arg(command), 5000);
}

void ProcessTreeController::onKillFinished(const QString &processName, bool ok, const QString &output)
{
    const QString said = output.simplified();
    if (!ok) {
        if (m_pendingKill.name == processName)
            m_pendingKill = PendingKill();
        m_statusBar->showMessage(tr("Processes: could not kill %1 — %2")
                                     .arg(processName, said.isEmpty() ? tr("killall failed") : said),
                                 kNotifyMs);
        return;
    }
    m_statusBar->showMessage(tr("Processes: %1 — reading the tree again in %2 s")
                                 .arg(said.isEmpty() ? tr("killed %1").arg(processName) : said)
                                 .arg(kRefreshAfterKillMs / 1000),
                             kNotifyMs);
    // Only a reading started from now on can tell what the kill did.
    if (m_pendingKill.name == processName) {
        m_pendingKill.armed    = true;
        m_pendingKill.armAfter = m_refreshSerial;
    }
    QTimer::singleShot(kRefreshAfterKillMs, this, &ProcessTreeController::refresh);
}

void ProcessTreeController::reportKillOutcome()
{
    if (m_pendingKill.name.isEmpty() || !m_pendingKill.armed
        || m_refreshSerial <= m_pendingKill.armAfter)
        return;
    const PendingKill kill = m_pendingKill;
    m_pendingKill = PendingKill();
    if (kill.device != m_monitor->device())
        return;

    QStringList stillRunning, startedAgain;
    for (const ProcessNode &node : m_monitor->nodes()) {
        if (node.notRunning || node.info.kernelThread || killallName(node) != kill.name)
            continue;
        if (kill.pids.contains(node.info.pid))
            stillRunning << QString::number(node.info.pid);
        else
            startedAgain << QString::number(node.info.pid);
    }

    QString text;
    if (!stillRunning.isEmpty())
        text = kill.force
            ? tr("⚠ %1 still runs (pid %2) after SIGKILL — it may be in uninterruptible sleep")
                  .arg(kill.name, stillRunning.join(QLatin1String(", ")))
            : tr("⚠ %1 still runs (pid %2) %3 s after SIGTERM — it may still be shutting down; "
                 "Force kill sends SIGKILL")
                  .arg(kill.name, stillRunning.join(QLatin1String(", ")))
                  .arg(kRefreshAfterKillMs / 1000);
    else if (!startedAgain.isEmpty())
        text = tr("%1 was killed and started again — now pid %2")
                   .arg(kill.name, startedAgain.join(QLatin1String(", ")));
    else
        text = tr("%1 was killed and is not running").arg(kill.name);
    m_statusBar->showMessage(QStringLiteral("Processes: ") + text, kNotifyMs);
}

void ProcessTreeController::copySelectedRow()
{
    const QModelIndex current = m_view->currentIndex();
    if (!current.isValid())
        return;
    QStringList cells;
    for (int column = 0; column < Model::ColumnCount; ++column)
        cells << current.siblingAtColumn(column).data(Qt::DisplayRole).toString();
    QApplication::clipboard()->setText(cells.join(QLatin1Char('\t')));
}

void ProcessTreeController::reportNewIssues()
{
    // By service, else by name: an app that crashed and is gone is still the same app.
    QHash<QString, Counts> now;
    for (const ProcessNode &node : m_monitor->nodes()) {
        const QString id = node.service.isEmpty() ? QStringLiteral("name:") + node.info.name
                                                  : QStringLiteral("svc:") + node.service;
        Counts &counts = now[id];
        counts.restarts   = qMax(counts.restarts, node.restarts);
        counts.crashes    = qMax(counts.crashes, node.crashes);
        counts.anrs       = qMax(counts.anrs, node.anrs);
        counts.failures   = qMax(counts.failures, node.failures);
        counts.restarting = counts.restarting || node.serviceState == QLatin1String("restarting");
    }

    if (m_haveBaseline) {
        QStringList news;
        for (auto it = now.cbegin(); it != now.cend(); ++it) {
            const Counts before = m_lastCounts.value(it.key());
            const Counts &after = it.value();
            const QString name = it.key().mid(it.key().indexOf(QLatin1Char(':')) + 1);
            if (after.crashes > before.crashes)
                news << tr("%1 crashed").arg(name);
            else if (after.anrs > before.anrs)
                news << tr("%1 is not responding (ANR)").arg(name);
            else if (after.restarting && !before.restarting)
                news << tr("%1 died — init will restart it").arg(name);
            else if (after.restarts > before.restarts)
                news << tr("%1 restarted").arg(name);
            else if (after.failures > before.failures)
                news << tr("%1 exited with an error").arg(name);
        }
        if (!news.isEmpty()) {
            news.sort();
            QString text = QStringLiteral("⚠ ") + news.mid(0, kMaxNotified).join(QLatin1String("; "));
            if (news.size() > kMaxNotified)
                text += tr("  (+%1 more — see ⚠ Issues in the Processes tab)").arg(news.size() - kMaxNotified);
            m_statusBar->showMessage(text, kNotifyMs);
        }
    }
    m_lastCounts   = now;
    m_haveBaseline = true;
}
