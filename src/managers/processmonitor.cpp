#include "processmonitor.h"

#include "adbcommand.h"
#include "adbexecutor.h"
#include "adbmanager.h"
#include "processdetailsparser.h"
#include "processsnapshotparser.h"

#include <QFile>
#include <QPair>
#include <QTimer>
#include <QtConcurrent/QtConcurrent>

namespace {
/** Reading every /proc/<pid>/stat and the logs takes well under this. */
constexpr int kTimeoutMs = 20000;
constexpr int kKillTimeoutMs = 10000;
} // namespace

ProcessMonitor::ProcessMonitor(QObject *parent)
    : QObject(parent)
{
    m_liveTimer = new QTimer(this);
    m_liveTimer->setInterval(kLiveIntervalMs);
    connect(m_liveTimer, &QTimer::timeout, this, &ProcessMonitor::refresh);
    connect(&m_watcher, &QFutureWatcher<ProcessSnapshot>::finished,
            this, &ProcessMonitor::onFinished);
}

void ProcessMonitor::setDevice(const QString &serial)
{
    if (serial == m_serial)
        return;
    m_serial = serial;
    ++m_generation;
    m_pending = false;
    // The history stays: a device that only dropped off USB comes back in the
    // same boot, and its earlier restarts still count. ProcessTreeBuilder starts
    // it afresh for another device or a new boot id.
    m_snapshot = ProcessSnapshot();
    m_nodes.clear();
    emit cleared();
}

void ProcessMonitor::setLive(bool on)
{
    if (on) {
        refresh();
        m_liveTimer->start();
    } else {
        m_liveTimer->stop();
    }
}

bool ProcessMonitor::isLive() const
{
    return m_liveTimer->isActive();
}

void ProcessMonitor::kill(const QString &processName, bool force)
{
    if (m_serial.isEmpty() || processName.isEmpty())
        return;
    const QString serial  = m_serial;
    const QString adbPath = AdbManager::instance().getAdbPath();

    auto *watcher = new QFutureWatcher<AdbProcessResult>(this);
    connect(watcher, &QFutureWatcher<AdbProcessResult>::finished, this,
            [this, watcher, processName]() {
        const AdbProcessResult result = watcher->result();
        watcher->deleteLater();
        // killall says what it did on stdout (-v) and what it could not on stderr.
        const QString output = (result.standardOutput + QLatin1Char('\n')
                                + result.standardError).trimmed();
        emit killFinished(processName, result.completed(),
                          output.isEmpty() ? result.errorMessage() : output);
    });
    watcher->setFuture(QtConcurrent::run([serial, adbPath, processName, force]() {
        return AdbExecutor::run(adbPath, AdbCommand::killAll(serial, processName, force),
                                kKillTimeoutMs);
    }));
}

void ProcessMonitor::loadDetails(const ProcessDetailsRequest &request)
{
    if (m_serial.isEmpty())
        return;
    const QString serial  = m_serial;
    const QString adbPath = AdbManager::instance().getAdbPath();

    auto *watcher = new QFutureWatcher<ProcessDetails>(this);
    connect(watcher, &QFutureWatcher<ProcessDetails>::finished, this, [this, watcher, serial]() {
        const ProcessDetails details = watcher->result();
        watcher->deleteLater();
        if (serial == m_serial)   // not about a device that is gone
            emit detailsLoaded(details);
    });
    watcher->setFuture(QtConcurrent::run([serial, adbPath, request]() {
        const AdbProcessResult result = AdbExecutor::run(
            adbPath, AdbCommand::processDetails(serial, request), kTimeoutMs);
        ProcessDetails details = ProcessDetailsParser::parse(result.standardOutput, request);
        if (!result.completed() && !details.error.isEmpty())
            details.error = result.errorMessage(details.error);
        return details;
    }));
}

void ProcessMonitor::saveDeviceFile(const QString &devicePath, const QString &localPath)
{
    if (m_serial.isEmpty())
        return;
    const QString serial  = m_serial;
    const QString adbPath = AdbManager::instance().getAdbPath();

    using Saved = QPair<bool, QString>;
    auto *watcher = new QFutureWatcher<Saved>(this);
    connect(watcher, &QFutureWatcher<Saved>::finished, this, [this, watcher, localPath]() {
        const Saved saved = watcher->result();
        watcher->deleteLater();
        emit deviceFileSaved(localPath, saved.first, saved.second);
    });
    watcher->setFuture(QtConcurrent::run([serial, adbPath, devicePath, localPath]() -> Saved {
        const AdbProcessResult result = AdbExecutor::run(
            adbPath, AdbCommand::readDeviceFile(serial, devicePath), kTimeoutMs);
        if (!result.completed() || result.standardOutput.isEmpty())
            return {false, result.errorMessage(QObject::tr("could not read %1").arg(devicePath))};
        QFile file(localPath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return {false, file.errorString()};
        file.write(result.standardOutput.toUtf8());
        return {true, QString()};
    }));
}

void ProcessMonitor::refresh()
{
    if (m_serial.isEmpty())
        return;
    if (m_inFlight) {
        m_pending = true;
        return;
    }
    m_inFlight = true;
    m_pending  = false;
    m_runningGeneration = m_generation;
    emit refreshStarted();

    const QString serial  = m_serial;
    const QString adbPath = AdbManager::instance().getAdbPath();
    m_watcher.setFuture(QtConcurrent::run([serial, adbPath]() {
        const AdbProcessResult result = AdbExecutor::run(
            adbPath, AdbCommand::processSnapshot(serial, /*withLogs=*/true), kTimeoutMs);
        ProcessSnapshot snapshot = ProcessSnapshotParser::parse(result.standardOutput);
        snapshot.serial = serial;
        if (snapshot.processes.isEmpty())
            snapshot.error = result.errorMessage(snapshot.error);
        return snapshot;
    }));
}

void ProcessMonitor::onFinished()
{
    m_inFlight = false;
    ProcessSnapshot snapshot = m_watcher.result();

    if (m_runningGeneration == m_generation) {
        if (snapshot.processes.isEmpty()) {
            emit failed(snapshot.error);
        } else {
            // Against the history, which outlives the disconnect a reboot causes.
            const bool rebooted = m_history.serial == snapshot.serial
                               && !m_history.bootId.isEmpty() && !snapshot.bootId.isEmpty()
                               && snapshot.bootId != m_history.bootId;
            m_nodes    = ProcessTreeBuilder::build(snapshot, m_history);
            m_snapshot = std::move(snapshot);
            if (rebooted)
                emit deviceRebooted();
            emit updated();
        }
    } else {
        // Read from the device that was selected before; read the new one.
        m_pending = !m_serial.isEmpty();
    }

    if (m_pending)
        refresh();
}
