#ifndef PROCESSTREECONTROLLER_H
#define PROCESSTREECONTROLLER_H

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>

#include "processdetails.h"
#include "processinfo.h"

QT_BEGIN_NAMESPACE
class QCheckBox;
class QLabel;
class QLineEdit;
class QModelIndex;
class QPlainTextEdit;
class QPoint;
class QPushButton;
class QSplitter;
class QStackedWidget;
class QStatusBar;
class QTimer;
class QTreeView;
class QWidget;
QT_END_NAMESPACE

class ProcessDetailsPanel;
class ProcessMonitor;
class ProcessTimelineView;
class ProcessTreeFilter;
class ProcessTreeModel;

/**
 * Owns the Processes tab: the process tree of the selected device, from
 * init (pid 1) down, with when each process started, how often it was
 * restarted and whether it crashed.
 *
 * Two views of the same reading: Tree (who started whom) and Timeline (when,
 * in boot order). Search, ⚠ Issues and the kernel-thread switch apply to
 * both, and both select into the same details pane.
 *
 * Builds its widgets into the page it is given. Refresh (F5) reads the
 * device again; Live does so every few seconds and reports new restarts and
 * crashes in the status bar, whichever tab is open.
 */
class ProcessTreeController : public QObject
{
    Q_OBJECT

public:
    ProcessTreeController(QWidget *page, QStatusBar *statusBar, QObject *parent = nullptr);

    void setup();
    /** The device every tab talks to; empty while none is online. */
    void setDevice(const QString &serial);
    /** The tab came into view: read the device unless it is already shown. */
    void activate();

signals:
    /** The user asked to see these pids' lines in the Logcat tab. */
    void filterLogcatRequested(const QStringList &pids);

private:
    /** Restart / crash / ANR counts of one process, to spot what is new. */
    struct Counts {
        int  restarts = 0;
        int  crashes  = 0;
        int  anrs     = 0;
        int  failures = 0;
        bool restarting = false;
    };

    void buildUi();
    void refresh();

    /** Show the timeline (true) or the tree. */
    void setTimelineShown(bool timeline);
    /** Hand the timeline the rows the tree shows, in start order. */
    void updateTimeline();

    void onRefreshStarted();
    void onUpdated();
    void onFailed(const QString &error);
    void onCleared();

    void onSearchEdited();
    void applySearch();
    /** Select the next (+1) or previous (-1) search match. */
    void selectMatch(int step);
    QList<QModelIndex> searchMatches() const;

    /** Expand everything, then collapse what the user collapsed (not while filtering). */
    void applyExpansion();
    void restoreViewState(const QString &selectedKey, int scrollValue);
    QModelIndex proxyIndexForKey(const QString &key) const;

    void updateSummary();
    void updateIssuesButton();
    /** Overview of the current row, and its device details when it is a new process. */
    void updateDetails();
    /** Read the selected process's crashes, denials, runtime and threads (after a short pause). */
    void scheduleDetails(bool force);
    void loadDetails();
    ProcessDetailsRequest detailsRequest(const ProcessNode &node) const;
    void onDetailsLoaded(const ProcessDetails &details);
    void saveDeviceFile(const QString &devicePath);
    const ProcessNode *currentNode() const;
    QString describe(const ProcessNode &node) const;
    QString legend() const;
    /** "13:51:29.240" in the device's time zone, for a time since boot. */
    QString clockTime(qint64 bootMs) const;

    void showContextMenu(const QPoint &pos);
    /** The right-click menu of one process, from the tree or the timeline. */
    void showProcessMenu(ProcessNode node, const QPoint &globalPos);
    /** Ask, then run `adb shell killall [-9] <name>` and read the tree again. */
    void killProcess(const ProcessNode &node, bool force);
    void onKillFinished(const QString &processName, bool ok, const QString &output);
    /** After the reading that follows a kill: gone, started again, or still running. */
    void reportKillOutcome();
    void copySelectedRow();
    /** In live mode, say in the status bar what crashed or restarted since the last reading. */
    void reportNewIssues();

    QWidget        *m_page      = nullptr;
    QStatusBar     *m_statusBar = nullptr;
    ProcessMonitor    *m_monitor = nullptr;
    ProcessTreeModel  *m_model   = nullptr;
    ProcessTreeFilter *m_filter  = nullptr;

    QTreeView      *m_view       = nullptr;
    ProcessTimelineView *m_timeline = nullptr;
    QStackedWidget *m_stack      = nullptr;
    ProcessDetailsPanel *m_details = nullptr;
    QSplitter      *m_splitter   = nullptr;
    QPushButton    *m_btnTree     = nullptr;
    QPushButton    *m_btnTimeline = nullptr;
    QPushButton    *m_btnFitBoot  = nullptr;
    QPushButton    *m_btnFitAll   = nullptr;
    QPushButton    *m_btnExpand   = nullptr;
    QPushButton    *m_btnCollapse = nullptr;
    QLineEdit      *m_search     = nullptr;
    QLabel         *m_matchLabel = nullptr;
    QLabel         *m_summary    = nullptr;
    QLabel         *m_bootLine   = nullptr;
    QLabel         *m_coverage   = nullptr;
    QPushButton    *m_btnRefresh = nullptr;
    QPushButton    *m_btnLive    = nullptr;
    QPushButton    *m_btnIssues  = nullptr;
    QCheckBox      *m_chkKernel  = nullptr;
    QTimer         *m_searchDebounce = nullptr;

    QSet<QString>  m_collapsedKeys;
    bool           m_restoring      = false;
    bool           m_defaultsApplied = false;
    bool           m_busy           = false;
    QString        m_lastError;
    QString        m_readAt;        ///< host time of the last reading

    QHash<QString, Counts> m_lastCounts;
    bool           m_haveBaseline = false;

    /** A kill whose outcome the next reading will tell. */
    struct PendingKill {
        QString   name;          ///< as killall got it
        QString   device;
        QSet<int> pids;          ///< the processes of that name when it was sent
        bool      force    = false;
        bool      armed    = false;   ///< killall has run
        quint64   armAfter = 0;       ///< only readings started after this one count
    };
    PendingKill    m_pendingKill;
    quint64        m_refreshSerial = 0;   ///< bumped by every refresh that starts

    QTimer        *m_detailsTimer = nullptr;
    /** "key#pid" of the process the details pane shows or is reading. */
    QString        m_detailsIdentity;
};

#endif // PROCESSTREECONTROLLER_H
