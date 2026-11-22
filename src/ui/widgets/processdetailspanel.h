#ifndef PROCESSDETAILSPANEL_H
#define PROCESSDETAILSPANEL_H

#include <QWidget>

#include "processdetails.h"

class QLabel;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QSplitter;
class QTabWidget;
class QTreeWidget;

/**
 * The Processes tab's bottom pane, for the selected process:
 *
 *   Overview  where it came from and its history (from the tree, no adb)
 *   Crash     why it died: crash stacks grouped by signature, tombstones,
 *             ANR traces, ActivityManager's exit records
 *   SELinux   the denials of its context / pids, grouped by what was denied
 *   Runtime   state, kernel wait, CPU now and in total, memory, OOM score,
 *             scheduling, cgroups, capabilities, main thread's kernel stack
 *   RAM       PSS / USS / RSS / swap / DMA-BUF, the largest mappings,
 *             Android's own breakdown (dumpsys meminfo), and how PSS moved
 *             between the readings of this session
 *   Threads   every thread with its CPU now; a thread's kernel stack beside
 *
 * Everything but Overview comes from one ProcessDetails reading, taken when
 * the process is selected and when "Read again" is pressed — not by Live.
 */
class ProcessDetailsPanel : public QWidget
{
    Q_OBJECT

public:
    enum Tab { OverviewTab, CrashTab, SelinuxTab, RuntimeTab, RamTab, ThreadsTab };

    explicit ProcessDetailsPanel(QWidget *parent = nullptr);

    /** Overview: the tree's description of the selection, or the legend. */
    void setOverview(const QString &text);
    /** No process to read: the other tabs say @p reason. */
    void clearDetails(const QString &reason);
    /** A reading of @p name has started. */
    void setLoading(const QString &name);
    void setDetails(const ProcessDetails &details);

signals:
    void reloadRequested();
    /** Save this tombstone / ANR trace from the device. */
    void saveFileRequested(const QString &devicePath);

private:
    QPlainTextEdit *makeText(QWidget *parent);
    /** Replace the text, keeping the scroll position when it did not change. */
    static void setText(QPlainTextEdit *view, const QString &text);
    void setTitles(int crashes, bool crashAlert, int denials, bool denialAlert, int threads);

    QString crashText(const ProcessDetails &d) const;
    QString selinuxText(const ProcessDetails &d) const;
    QString runtimeText(const ProcessDetails &d) const;
    QString ramText(const ProcessDetails &d) const;
    void    fillThreads(const ProcessDetails &d);
    void    showThreadStack();
    void    fillSaveMenu(const ProcessDetails &d);

    /** "11-22 20:02:54.043" in the device's time zone. */
    QString clock(const ProcessDetails &d, qint64 epochMs, bool withMs = true) const;

    QTabWidget     *m_tabs        = nullptr;
    QPlainTextEdit *m_overview    = nullptr;
    QPlainTextEdit *m_crash       = nullptr;
    QPlainTextEdit *m_selinux     = nullptr;
    QPlainTextEdit *m_runtime     = nullptr;
    QPlainTextEdit *m_ram         = nullptr;
    QTreeWidget    *m_threads     = nullptr;
    QPlainTextEdit *m_threadStack = nullptr;
    QSplitter      *m_threadSplit = nullptr;
    QWidget        *m_crashBar    = nullptr;
    QLabel         *m_crashNote   = nullptr;
    QPushButton    *m_saveFile    = nullptr;
    QMenu          *m_saveMenu    = nullptr;
    QLabel         *m_status      = nullptr;
    QPushButton    *m_reload      = nullptr;

    ProcessDetails  m_details;
    bool            m_haveDetails = false;

    /** One reading's memory: each reading of a process adds one, for its trend. */
    struct MemorySample {
        qint64 atMs     = 0;    ///< host time
        qint64 pssKb    = -1;
        qint64 ussKb    = -1;
        qint64 rssKb    = -1;
        qint64 swapKb   = -1;
        qint64 dmabufKb = -1;
    };
    QHash<QString, QVector<MemorySample>> m_memoryHistory;   ///< by "key#pid", this session
};

#endif // PROCESSDETAILSPANEL_H
