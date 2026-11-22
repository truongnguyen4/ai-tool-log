#ifndef PROCESSMONITOR_H
#define PROCESSMONITOR_H

#include <QFutureWatcher>
#include <QObject>
#include <QString>
#include <QVector>

#include "processdetails.h"
#include "processinfo.h"
#include "processtreebuilder.h"

class QTimer;

/**
 * Reads a device's process tree, on request or live.
 *
 * One refresh is one adb round trip (AdbCommand::processSnapshot), run off
 * the UI thread. Results are folded into a per-boot ProcessHistory so that a
 * service or app coming back with a new pid between two refreshes counts as
 * a restart; a new boot id starts the history afresh.
 *
 * Live mode refreshes on a timer, so restarts and crashes show up while they
 * happen, whichever tab is open.
 */
class ProcessMonitor : public QObject
{
    Q_OBJECT

public:
    /** How often live mode refreshes. */
    static constexpr int kLiveIntervalMs = 3000;

    explicit ProcessMonitor(QObject *parent = nullptr);

    /** Follow @p serial; the last reading is dropped, the boot's history kept. */
    void setDevice(const QString &serial);
    QString device() const { return m_serial; }

    /** Read the device again; a refresh asked for while one runs follows it. */
    void refresh();
    bool isBusy() const { return m_inFlight; }

    void setLive(bool on);
    bool isLive() const;

    /** `adb shell killall [-9] <name>` on the device; answers with killFinished(). */
    void kill(const QString &processName, bool force);

    /**
     * Read what the Processes tab shows about one process (crashes, SELinux
     * denials, runtime, threads); answers with detailsLoaded(). Not part of
     * refresh(): it is read when a process is selected.
     */
    void loadDetails(const ProcessDetailsRequest &request);
    /** Copy a text file from the device (a tombstone, an ANR trace) to @p localPath. */
    void saveDeviceFile(const QString &devicePath, const QString &localPath);

    /** True once a refresh of the current device has completed. */
    bool hasData() const { return !m_snapshot.processes.isEmpty(); }
    const ProcessSnapshot      &snapshot() const { return m_snapshot; }
    const QVector<ProcessNode> &nodes() const    { return m_nodes; }

signals:
    void refreshStarted();
    /** snapshot() and nodes() hold a new reading. */
    void updated();
    void failed(const QString &error);
    /** The device booted again since the last reading; its history was reset. */
    void deviceRebooted();
    /** The device changed; snapshot() and nodes() are empty. */
    void cleared();
    /** killall ran; @p output is what it printed, or why it failed. */
    void killFinished(const QString &processName, bool ok, const QString &output);
    /** What loadDetails() read; details.error says why it is empty. */
    void detailsLoaded(const ProcessDetails &details);
    void deviceFileSaved(const QString &localPath, bool ok, const QString &error);

private:
    void onFinished();

    QString                         m_serial;
    QFutureWatcher<ProcessSnapshot> m_watcher;
    QTimer                         *m_liveTimer = nullptr;
    bool                            m_inFlight  = false;
    bool                            m_pending   = false;
    /** Bumped by setDevice(), so a reading of the previous device is ignored. */
    quint64                         m_generation = 0;
    quint64                         m_runningGeneration = 0;

    ProcessHistory       m_history;
    ProcessSnapshot      m_snapshot;
    QVector<ProcessNode> m_nodes;
};

#endif // PROCESSMONITOR_H
