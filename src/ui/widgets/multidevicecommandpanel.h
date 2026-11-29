#ifndef MULTIDEVICECOMMANDPANEL_H
#define MULTIDEVICECOMMANDPANEL_H

#include <QDateTime>
#include <QElapsedTimer>
#include <QProcess>
#include <QString>
#include <QStringDecoder>
#include <QTextCursor>
#include <QVector>
#include <QWidget>

#include <functional>
#include <memory>
#include <vector>

#include "multidevicecommand.h"

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

/**
 * "Run Command" page of the Devices tab: one command, run at the same time on
 * every ticked device (MultiDeviceCommand says how the text is read).
 *
 * Each device gets its own adb process. The result list shows every device's
 * state, exit code and time; the output shows all devices one section after
 * the other (live), or one device alone when it is picked in the list.
 * Stop kills what still runs; an optional timeout does the same.
 */
class MultiDeviceCommandPanel : public QWidget
{
    Q_OBJECT
public:
    struct Target {
        QString serial;
        QString name;   ///< e.g. "Memor 12 (S/N)"
    };
    using AdbPathProvider = std::function<QString()>;

    explicit MultiDeviceCommandPanel(AdbPathProvider adbPath, QWidget *parent = nullptr);
    ~MultiDeviceCommandPanel() override;

    /** The devices the next run goes to; @p offlineCount ticked ones are unreachable. */
    void setTargets(const QVector<Target> &targets, int offlineCount = 0);

    bool isRunning() const { return m_activeCount > 0; }

protected:
    /** Up / Down in the command box walk through the command history. */
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum class State { Running, Succeeded, Failed, NotStarted, Stopped, TimedOut };

    struct DeviceRun {
        QString           serial;
        QString           name;
        QString           commandLine;   ///< what runs, as shown to the user
        QProcess         *process = nullptr;
        QStringDecoder    decoder{QStringDecoder::Utf8};
        QElapsedTimer     clock;
        qint64            elapsedMs = 0;
        State             state = State::Running;
        State             stopReason = State::Running;  ///< Stopped / TimedOut once asked to
        int               exitCode = -1;
        QString           errorText;
        QString           output;         ///< everything shown so far (capped)
        QString           pending;        ///< read, not shown yet
        bool              truncated = false;
        QTreeWidgetItem  *item = nullptr;
        QTextCursor       insertAt;       ///< where its next output goes in the view
    };

    void buildUi();
    void runCommand();
    void stopAll(State reason);
    void startDevice(DeviceRun *run, const QString &adbPath, const MultiDeviceCommand &command);
    void readOutput(DeviceRun *run);
    void onProcessFinished(DeviceRun *run, int exitCode, QProcess::ExitStatus status);
    void completeDevice(DeviceRun *run, State state);
    void onAllFinished();
    void flushPending();
    void flushRun(DeviceRun *run);
    void insertIntoView(DeviceRun *run, const QString &text);
    void renderView();
    void releaseProcesses();
    void clearResults();
    void saveOutput();
    void rememberCommand(const QString &text);
    /** Terminal-style history: @p step +1 = older (Up), -1 = newer (Down). */
    void stepHistory(int step);
    /** Seconds from the timeout box; 0 = no limit. */
    int timeoutSeconds() const;

    void updateTargetsLabel();
    void updateControls();
    void updateDeviceItem(DeviceRun *run);
    void updateSummary();
    void showMessage(const QString &text, bool isError);

    QString sectionHeader(const DeviceRun &run) const;
    QString sectionFooter(const DeviceRun &run) const;
    QString stateText(const DeviceRun &run) const;
    QString allOutputText() const;

    AdbPathProvider  m_adbPath;
    QVector<Target>  m_targets;
    int              m_offlineCount = 0;

    // Current (or last) run.
    std::vector<std::unique_ptr<DeviceRun>> m_runs;
    MultiDeviceCommand m_command;
    QString          m_runNote;       ///< kept under the result (e.g. a dropped "-s X")
    QDateTime        m_startedAt;
    QElapsedTimer    m_runClock;
    int              m_activeCount = 0;
    QString          m_viewSerial;    ///< device shown alone; empty = all devices

    QStringList      m_history;          ///< most recent first
    int              m_historyIndex = -1; ///< -1 = the text being typed
    QString          m_historyDraft;      ///< that text, while walking the history

    QLabel          *m_targetsLabel  = nullptr;
    QLineEdit       *m_input         = nullptr;
    QPushButton     *m_runButton     = nullptr;
    QPushButton     *m_stopButton    = nullptr;
    QLineEdit       *m_timeout       = nullptr;
    QPushButton     *m_clearButton   = nullptr;
    QPushButton     *m_saveButton    = nullptr;
    QLabel          *m_messageLabel  = nullptr;
    QTreeWidget     *m_results       = nullptr;
    QTreeWidgetItem *m_allItem       = nullptr;
    QPlainTextEdit  *m_view          = nullptr;
    QTimer          *m_flushTimer    = nullptr;
    QTimer          *m_timeoutTimer  = nullptr;
};

#endif // MULTIDEVICECOMMANDPANEL_H
