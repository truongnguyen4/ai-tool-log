#include "multidevicecommandpanel.h"

#include "colorscheme.h"
#include "components/components.h"
#include "widgetstyling.h"

#include <QDir>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIntValidator>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollBar>
#include <QSettings>
#include <QSplitter>
#include <QStyle>
#include <QTextDocument>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {

/** Output kept per device; a runaway stream (logcat) stops growing here. */
constexpr qsizetype kMaxOutputChars = 2 * 1024 * 1024;
/** How often output read from the processes is put on screen. */
constexpr int kFlushIntervalMs = 60;
constexpr int kHistoryMax = 30;
constexpr int kMaxTimeoutSeconds = 3600;
constexpr int kTargetNamesShown = 4;

const char *const kHistoryKey = "devices/runCommandHistory";
const char *const kTimeoutKey = "devices/runCommandTimeoutSeconds";

QString formatDuration(qint64 ms)
{
    if (ms < 10'000)
        return QStringLiteral("%1 s").arg(ms / 1000.0, 0, 'f', 2);
    if (ms < 60'000)
        return QStringLiteral("%1 s").arg(ms / 1000.0, 0, 'f', 1);
    return QStringLiteral("%1m %2s").arg(ms / 60'000).arg((ms / 1000) % 60, 2, 10, QLatin1Char('0'));
}

} // namespace

MultiDeviceCommandPanel::MultiDeviceCommandPanel(AdbPathProvider adbPath, QWidget *parent)
    : QWidget(parent)
    , m_adbPath(std::move(adbPath))
{
    buildUi();
    updateTargetsLabel();
    updateControls();
}

MultiDeviceCommandPanel::~MultiDeviceCommandPanel()
{
    m_flushTimer->stop();
    m_timeoutTimer->stop();
    // Nothing may call back into a half-destroyed panel, and no adb process
    // may outlive the app.
    releaseProcesses();
}

// ─────────────────────────────────────────────────────────────────────────────
// UI
// ─────────────────────────────────────────────────────────────────────────────

void MultiDeviceCommandPanel::buildUi()
{
    using namespace UiComponents;

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(20, 18, 20, 20);
    outer->setSpacing(14);

    auto *card = new QFrame(this);
    card->setObjectName(QStringLiteral("devCmdCard"));
    card->setProperty("class", "devCard");
    card->setFrameShape(QFrame::NoFrame);
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(18, 16, 18, 16);
    cardLayout->setSpacing(10);

    // ── Title + targets ──────────────────────────────────────────────────────
    auto *titleRow = new QHBoxLayout;
    titleRow->setSpacing(12);
    auto *title = new QLabel(tr("RUN ADB COMMAND"), card);
    title->setObjectName(QStringLiteral("devCmdTitle"));
    m_targetsLabel = Label::caption(QString(), card);
    m_targetsLabel->setObjectName(QStringLiteral("devCmdTargets"));
    titleRow->addWidget(title);
    titleRow->addWidget(m_targetsLabel, 1);
    cardLayout->addLayout(titleRow);

    // ── Command + Run / Stop ─────────────────────────────────────────────────
    // A plain line edit, like the Dumpsys tab's command box. Earlier commands
    // come back with Up / Down, as in a terminal (no inline completion, which
    // would turn "reboot" + Enter into a longer command from the history).
    auto *commandRow = new QHBoxLayout;
    commandRow->setSpacing(8);
    m_input = new QLineEdit(card);
    m_input->setObjectName(QStringLiteral("devCmdInput"));
    m_input->setPlaceholderText(
        tr("Shell command, e.g. getprop ro.build.fingerprint — or an adb command, e.g. adb install -r app.apk"));
    m_input->setClearButtonEnabled(true);
    m_input->setToolTip(tr("Enter runs the command; ↑ / ↓ bring back earlier commands."));
    m_input->installEventFilter(this);
    m_history = QSettings().value(QLatin1String(kHistoryKey)).toStringList();

    m_runButton = Button::make(tr("Run"), ButtonVariant::Primary, card);
    m_runButton->setObjectName(QStringLiteral("devCmdRun"));
    m_stopButton = Button::make(tr("Stop"), ButtonVariant::Danger, card);
    m_stopButton->setObjectName(QStringLiteral("devCmdStop"));
    m_stopButton->setToolTip(tr("Kill the adb processes still running"));
    commandRow->addWidget(m_input, 1);
    commandRow->addWidget(m_runButton);
    commandRow->addWidget(m_stopButton);
    cardLayout->addLayout(commandRow);

    // ── How the text is read + options ───────────────────────────────────────
    auto *optionsRow = new QHBoxLayout;
    optionsRow->setSpacing(8);
    auto *hint = Label::caption(
        tr("Runs as  adb -s <serial> shell <command>  on every ticked device, all at once. "
           "Start with \"adb\" for any other adb command (install, push, pull, root, reboot…). "
           "{serial} is replaced by each device's serial."), card);
    hint->setObjectName(QStringLiteral("devCmdHint"));
    hint->setWordWrap(true);
    optionsRow->addWidget(hint, 1);

    // Seconds as typed: a spin box's arrow buttons are not themed here.
    auto *timeoutLabel = Label::caption(tr("Timeout (s)"), card);
    m_timeout = new QLineEdit(card);
    m_timeout->setObjectName(QStringLiteral("devCmdTimeout"));
    m_timeout->setValidator(new QIntValidator(0, kMaxTimeoutSeconds, m_timeout));
    m_timeout->setPlaceholderText(tr("none"));
    m_timeout->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_timeout->setFixedWidth(m_timeout->fontMetrics().horizontalAdvance(QStringLiteral("00000")) + 28);
    m_timeout->setToolTip(tr("Kill a device's command when it runs longer than this many seconds. "
                             "Empty = no limit (use Stop for endless commands such as logcat)."));
    if (const int saved = QSettings().value(QLatin1String(kTimeoutKey), 0).toInt(); saved > 0)
        m_timeout->setText(QString::number(qMin(saved, kMaxTimeoutSeconds)));
    m_clearButton = Button::make(tr("Clear"), ButtonVariant::Ghost, card, ButtonSize::Small);
    m_clearButton->setObjectName(QStringLiteral("devCmdClear"));
    m_saveButton = Button::make(tr("Save output…"), ButtonVariant::Ghost, card, ButtonSize::Small);
    m_saveButton->setObjectName(QStringLiteral("devCmdSave"));
    optionsRow->addWidget(timeoutLabel);
    optionsRow->addWidget(m_timeout);
    optionsRow->addSpacing(8);
    optionsRow->addWidget(m_clearButton);
    optionsRow->addWidget(m_saveButton);
    cardLayout->addLayout(optionsRow);

    m_messageLabel = Label::caption(QString(), card);
    m_messageLabel->setObjectName(QStringLiteral("devCmdMessage"));
    m_messageLabel->setWordWrap(true);
    m_messageLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_messageLabel->hide();
    cardLayout->addWidget(m_messageLabel);

    outer->addWidget(card);

    // ── Per-device results | output ──────────────────────────────────────────
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setObjectName(QStringLiteral("devCmdSplitter"));
    splitter->setChildrenCollapsible(false);

    m_results = new QTreeWidget(splitter);
    m_results->setObjectName(QStringLiteral("devCmdResults"));
    m_results->setColumnCount(3);
    m_results->setHeaderLabels({tr("Device"), tr("Result"), tr("Time")});
    m_results->setRootIsDecorated(false);
    m_results->setUniformRowHeights(true);
    m_results->setAlternatingRowColors(true);
    m_results->setSelectionMode(QAbstractItemView::SingleSelection);
    m_results->header()->setStretchLastSection(false);
    m_results->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_results->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_results->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_results->setMinimumWidth(260);
    m_results->setToolTip(tr("Pick a device to see its output alone"));

    m_allItem = new QTreeWidgetItem(m_results, {tr("All devices"), QString(), QString()});
    m_allItem->setData(0, Qt::UserRole, QString());
    QFont bold = m_allItem->font(0);
    bold.setBold(true);
    m_allItem->setFont(0, bold);
    m_results->setCurrentItem(m_allItem);

    m_view = new QPlainTextEdit(splitter);
    m_view->setObjectName(QStringLiteral("devCmdOutput"));
    m_view->setReadOnly(true);
    m_view->setLineWrapMode(QPlainTextEdit::NoWrap);
    // Output is inserted all the time; an undo history of it would only grow.
    m_view->setUndoRedoEnabled(false);
    WidgetStyling::addEmptyStateHint(
        m_view, tr("The output of every device appears here, one section per device."));

    splitter->addWidget(m_results);
    splitter->addWidget(m_view);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({320, 900});
    outer->addWidget(splitter, 1);

    // ── Timers ───────────────────────────────────────────────────────────────
    m_flushTimer = new QTimer(this);
    m_flushTimer->setInterval(kFlushIntervalMs);
    connect(m_flushTimer, &QTimer::timeout, this, &MultiDeviceCommandPanel::flushPending);

    m_timeoutTimer = new QTimer(this);
    m_timeoutTimer->setSingleShot(true);
    connect(m_timeoutTimer, &QTimer::timeout, this, [this] { stopAll(State::TimedOut); });

    // ── Wiring ───────────────────────────────────────────────────────────────
    connect(m_runButton, &QPushButton::clicked, this, &MultiDeviceCommandPanel::runCommand);
    connect(m_input, &QLineEdit::returnPressed, this, [this] {
        if (!isRunning())
            runCommand();
    });
    connect(m_input, &QLineEdit::textEdited, this, [this] { m_historyIndex = -1; });
    connect(m_stopButton, &QPushButton::clicked, this, [this] { stopAll(State::Stopped); });
    connect(m_clearButton, &QPushButton::clicked, this, &MultiDeviceCommandPanel::clearResults);
    connect(m_saveButton, &QPushButton::clicked, this, &MultiDeviceCommandPanel::saveOutput);
    connect(m_timeout, &QLineEdit::textChanged, this, [this] {
        QSettings().setValue(QLatin1String(kTimeoutKey), timeoutSeconds());
    });
    connect(m_results, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *current) {
        const QString serial = current ? current->data(0, Qt::UserRole).toString() : QString();
        if (serial == m_viewSerial)
            return;
        m_viewSerial = serial;
        renderView();
    });
}

void MultiDeviceCommandPanel::setTargets(const QVector<Target> &targets, int offlineCount)
{
    m_targets = targets;
    m_offlineCount = offlineCount;
    updateTargetsLabel();
    updateControls();
}

void MultiDeviceCommandPanel::updateTargetsLabel()
{
    QString text;
    QStringList names;
    for (const Target &target : m_targets)
        names << target.name;

    if (m_targets.isEmpty()) {
        text = tr("No device ticked: tick devices in the list on the left.");
    } else {
        QStringList shown = names.mid(0, kTargetNamesShown);
        if (names.size() > kTargetNamesShown)
            shown << tr("+%1 more").arg(names.size() - kTargetNamesShown);
        text = tr("%n device(s): ", nullptr, int(m_targets.size()))
               + shown.join(QStringLiteral("  ·  "));
    }
    if (m_offlineCount > 0)
        text += tr("  (%n ticked device(s) offline, skipped)", nullptr, m_offlineCount);

    m_targetsLabel->setText(text);
    m_targetsLabel->setToolTip(names.join(QLatin1Char('\n')));
}

void MultiDeviceCommandPanel::updateControls()
{
    const bool running = isRunning();
    const bool hasResults = !m_runs.empty();
    m_runButton->setEnabled(!running && !m_targets.isEmpty());
    m_runButton->setText(m_targets.size() > 1 ? tr("Run on %1 devices").arg(m_targets.size())
                                              : tr("Run"));
    m_stopButton->setEnabled(running);
    m_timeout->setEnabled(!running);
    m_clearButton->setEnabled(!running && hasResults);
    m_saveButton->setEnabled(!running && hasResults);
}

void MultiDeviceCommandPanel::showMessage(const QString &text, bool isError)
{
    m_messageLabel->setText(text);
    m_messageLabel->setVisible(!text.isEmpty());
    const QString state = isError ? QStringLiteral("error") : QString();
    if (m_messageLabel->property("state").toString() != state) {
        m_messageLabel->setProperty("state", state);
        m_messageLabel->style()->unpolish(m_messageLabel);
        m_messageLabel->style()->polish(m_messageLabel);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Running
// ─────────────────────────────────────────────────────────────────────────────

void MultiDeviceCommandPanel::runCommand()
{
    if (isRunning())
        return;

    const MultiDeviceCommand command = MultiDeviceCommand::parse(m_input->text());
    if (!command.isValid()) {
        showMessage(command.error, true);
        return;
    }
    if (m_targets.isEmpty()) {
        showMessage(tr("Tick at least one online device in the list on the left."), true);
        return;
    }
    QString adbPath = m_adbPath ? m_adbPath() : QString();
    if (adbPath.isEmpty())
        adbPath = QStringLiteral("adb");

    rememberCommand(command.text);

    const QString keepSerial = m_viewSerial;
    clearResults();

    m_command = command;
    m_startedAt = QDateTime::currentDateTime();
    m_runClock.start();

    QTreeWidgetItem *keepItem = nullptr;
    for (const Target &target : std::as_const(m_targets)) {
        auto run = std::make_unique<DeviceRun>();
        run->serial = target.serial;
        run->name = target.name.isEmpty() ? target.serial : target.name;
        run->commandLine = command.displayFor(target.serial);
        run->item = new QTreeWidgetItem(m_results, {run->name, QString(), QString()});
        run->item->setData(0, Qt::UserRole, run->serial);
        run->item->setToolTip(0, run->commandLine);
        if (run->serial == keepSerial)
            keepItem = run->item;
        m_runs.push_back(std::move(run));
    }
    m_activeCount = int(m_runs.size());

    for (const auto &run : m_runs)
        updateDeviceItem(run.get());
    updateSummary();

    // Stay on the device that was shown alone, when it runs again.
    if (keepItem)
        m_results->setCurrentItem(keepItem);
    renderView();

    m_runNote.clear();
    if (!command.droppedSelectors.isEmpty()) {
        m_runNote = tr("Ignored %1: the command runs on every ticked device.")
                        .arg(command.droppedSelectors.join(QStringLiteral(", ")));
    }
    const QString running = tr("Running on %n device(s)…", nullptr, int(m_runs.size()));
    showMessage(m_runNote.isEmpty() ? running : running + QLatin1Char(' ') + m_runNote, false);
    updateControls();

    m_flushTimer->start();
    if (const int seconds = timeoutSeconds(); seconds > 0)
        m_timeoutTimer->start(seconds * 1000);

    // Every run exists before the first process starts: a process that fails
    // to start reports back at once, and the count must already be complete.
    for (const auto &run : m_runs)
        startDevice(run.get(), adbPath, command);
}

void MultiDeviceCommandPanel::startDevice(DeviceRun *run, const QString &adbPath,
                                          const MultiDeviceCommand &command)
{
    auto *process = new QProcess(this);
    run->process = process;
    process->setProcessChannelMode(QProcess::MergedChannels);

    connect(process, &QProcess::readyReadStandardOutput, this, [this, run] { readOutput(run); });
    connect(process, &QProcess::finished, this,
            [this, run](int exitCode, QProcess::ExitStatus status) {
        onProcessFinished(run, exitCode, status);
    });
    // A process that never starts emits errorOccurred but not finished.
    connect(process, &QProcess::errorOccurred, this, [this, run](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;   // the others are followed by finished()
        if (run->process)
            run->errorText = run->process->errorString();
        completeDevice(run, State::NotStarted);
    });

    run->clock.start();
    process->start(adbPath, command.argumentsFor(run->serial));
    // No stdin: a command that would wait for input ends instead of hanging.
    process->closeWriteChannel();
}

void MultiDeviceCommandPanel::readOutput(DeviceRun *run)
{
    if (!run->process)
        return;
    const QByteArray bytes = run->process->readAllStandardOutput();
    if (bytes.isEmpty())
        return;
    // The decoder keeps a multi-byte character split across two reads whole.
    QString text = run->decoder.decode(bytes);
    text.remove(QLatin1Char('\r'));
    text.remove(QChar(QChar::Null));
    run->pending += text;
}

void MultiDeviceCommandPanel::onProcessFinished(DeviceRun *run, int exitCode,
                                                QProcess::ExitStatus status)
{
    if (run->state != State::Running)
        return;
    run->exitCode = exitCode;

    State state;
    if (run->stopReason != State::Running) {
        state = run->stopReason;
    } else if (status == QProcess::CrashExit) {
        state = State::Failed;
        run->errorText = tr("adb ended abnormally");
    } else {
        state = exitCode == 0 ? State::Succeeded : State::Failed;
    }
    completeDevice(run, state);
}

void MultiDeviceCommandPanel::completeDevice(DeviceRun *run, State state)
{
    if (run->state != State::Running)
        return;

    readOutput(run);   // whatever is still buffered
    run->state = state;
    run->elapsedMs = run->clock.isValid() ? run->clock.elapsed() : 0;
    flushRun(run);

    if (QProcess *process = run->process) {
        run->process = nullptr;
        process->disconnect(this);
        process->deleteLater();
    }

    if (!run->insertAt.isNull()) {
        QString footer = sectionFooter(*run);
        if (!run->output.isEmpty() && !run->output.endsWith(QLatin1Char('\n')))
            footer.prepend(QLatin1Char('\n'));
        insertIntoView(run, footer);
    }

    updateDeviceItem(run);
    if (--m_activeCount == 0)
        onAllFinished();
    updateSummary();
}

void MultiDeviceCommandPanel::stopAll(State reason)
{
    for (const auto &run : m_runs) {
        if (run->state == State::Running && run->process) {
            run->stopReason = reason;
            run->process->kill();
        }
    }
}

void MultiDeviceCommandPanel::onAllFinished()
{
    m_timeoutTimer->stop();
    m_flushTimer->stop();
    flushPending();

    int ok = 0;
    int failed = 0;
    for (const auto &run : m_runs) {
        if (run->state == State::Succeeded)
            ++ok;
        else
            ++failed;
    }
    const QString time = formatDuration(m_runClock.elapsed());
    QString summary = failed == 0
        ? tr("Done in %1: succeeded on %n device(s).", nullptr, ok).arg(time)
        : tr("Done in %1: %2 succeeded, %3 failed or stopped — pick a device "
             "on the left to see its output alone.").arg(time).arg(ok).arg(failed);
    if (!m_runNote.isEmpty())
        summary += QLatin1Char(' ') + m_runNote;
    showMessage(summary, failed > 0);
    updateControls();
}

void MultiDeviceCommandPanel::releaseProcesses()
{
    for (const auto &run : m_runs) {
        QProcess *process = run->process;
        if (!process)
            continue;
        run->process = nullptr;
        process->disconnect(this);
        if (process->state() != QProcess::NotRunning) {
            process->kill();
            process->waitForFinished(1000);
        }
        delete process;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Output
// ─────────────────────────────────────────────────────────────────────────────

void MultiDeviceCommandPanel::flushPending()
{
    for (const auto &run : m_runs)
        flushRun(run.get());
}

void MultiDeviceCommandPanel::flushRun(DeviceRun *run)
{
    if (run->pending.isEmpty())
        return;
    QString chunk;
    chunk.swap(run->pending);
    if (run->truncated)
        return;   // over the limit: the rest is dropped

    if (run->output.size() + chunk.size() > kMaxOutputChars) {
        chunk.truncate(kMaxOutputChars - run->output.size());
        chunk += tr("\n[… output cut here: more than %1 MB of text. The command keeps "
                    "running until it ends or is stopped …]\n")
                     .arg(kMaxOutputChars / (1024 * 1024));
        run->truncated = true;
    }
    run->output += chunk;
    insertIntoView(run, chunk);
}

void MultiDeviceCommandPanel::insertIntoView(DeviceRun *run, const QString &text)
{
    if (run->insertAt.isNull() || text.isEmpty())
        return;
    QScrollBar *bar = m_view->verticalScrollBar();
    const bool atEnd = bar->value() >= bar->maximum();
    const int position = bar->value();
    run->insertAt.insertText(text);
    bar->setValue(atEnd ? bar->maximum() : position);
}

QString MultiDeviceCommandPanel::sectionHeader(const DeviceRun &run) const
{
    return QStringLiteral("── %1 ──").arg(run.name);
}

QString MultiDeviceCommandPanel::sectionFooter(const DeviceRun &run) const
{
    const QString time = formatDuration(run.elapsedMs);
    switch (run.state) {
    case State::Running:
        return QString();
    case State::Succeeded:
    case State::Failed:
        if (!run.errorText.isEmpty())
            return tr("└─ %1 (exit %2) · %3").arg(run.errorText).arg(run.exitCode).arg(time);
        return tr("└─ exit %1 · %2").arg(run.exitCode).arg(time);
    case State::NotStarted:
        return tr("└─ could not start adb: %1").arg(run.errorText);
    case State::Stopped:
        return tr("└─ stopped after %1").arg(time);
    case State::TimedOut:
        return tr("└─ timed out after %1").arg(time);
    }
    return QString();
}

QString MultiDeviceCommandPanel::stateText(const DeviceRun &run) const
{
    switch (run.state) {
    case State::Running:    return tr("Running…");
    case State::Succeeded:  return tr("OK");
    case State::Failed:     return run.exitCode > 0 ? tr("Exit %1").arg(run.exitCode) : tr("Failed");
    case State::NotStarted: return tr("Not started");
    case State::Stopped:    return tr("Stopped");
    case State::TimedOut:   return tr("Timed out");
    }
    return QString();
}

void MultiDeviceCommandPanel::renderView()
{
    // Rebuilt from the per-device output: first take in what is pending, with
    // no cursor live, so nothing is inserted twice.
    for (const auto &run : m_runs)
        run->insertAt = QTextCursor();
    flushPending();

    QString text;
    std::vector<std::pair<DeviceRun *, qsizetype>> anchors;
    const auto appendFooter = [&text](const DeviceRun &run, const QString &footer) {
        if (run.state == State::Running)
            return;
        if (!run.output.isEmpty() && !run.output.endsWith(QLatin1Char('\n')))
            text += QLatin1Char('\n');
        text += footer;
    };

    if (m_viewSerial.isEmpty()) {
        if (!m_runs.empty())
            text += QStringLiteral("$ ") + m_command.text + QStringLiteral("\n\n");
        for (std::size_t i = 0; i < m_runs.size(); ++i) {
            DeviceRun *run = m_runs[i].get();
            text += sectionHeader(*run) + QLatin1Char('\n');
            text += run->output;
            anchors.emplace_back(run, text.size());
            appendFooter(*run, sectionFooter(*run));
            text += (i + 1 < m_runs.size()) ? QStringLiteral("\n\n") : QStringLiteral("\n");
        }
    } else {
        for (const auto &run : m_runs) {
            if (run->serial != m_viewSerial)
                continue;
            text += run->output;
            anchors.emplace_back(run.get(), text.size());
            appendFooter(*run, sectionFooter(*run));
            break;
        }
    }

    m_view->setPlainText(text);
    QTextDocument *document = m_view->document();
    for (const auto &[run, position] : anchors) {
        QTextCursor cursor(document);
        cursor.setPosition(int(qMin<qsizetype>(position, document->characterCount() - 1)));
        run->insertAt = cursor;
    }
    // One device alone reads like a terminal: follow its end.
    if (!m_viewSerial.isEmpty())
        m_view->verticalScrollBar()->setValue(m_view->verticalScrollBar()->maximum());
}

void MultiDeviceCommandPanel::updateDeviceItem(DeviceRun *run)
{
    if (!run->item)
        return;
    const ColorScheme &colors = ColorScheme::instance();
    QColor color;
    switch (run->state) {
    case State::Running:    color = colors.accent();    break;
    case State::Succeeded:  color = colors.success();   break;
    case State::Failed:
    case State::NotStarted: color = colors.danger();    break;
    case State::Stopped:
    case State::TimedOut:   color = colors.warning();   break;
    }
    run->item->setText(1, stateText(*run));
    run->item->setForeground(1, color);
    run->item->setText(2, run->state == State::Running ? QString() : formatDuration(run->elapsedMs));

    QString tip = run->commandLine;
    if (!run->errorText.isEmpty())
        tip += QLatin1Char('\n') + run->errorText;
    run->item->setToolTip(1, tip);
}

void MultiDeviceCommandPanel::updateSummary()
{
    const int total = int(m_runs.size());
    if (total == 0) {
        m_allItem->setText(1, QString());
        m_allItem->setText(2, QString());
        return;
    }
    int ok = 0;
    int done = 0;
    for (const auto &run : m_runs) {
        if (run->state != State::Running)
            ++done;
        if (run->state == State::Succeeded)
            ++ok;
    }
    const ColorScheme &colors = ColorScheme::instance();
    if (done < total) {
        m_allItem->setText(1, tr("%1/%2 done").arg(done).arg(total));
        m_allItem->setForeground(1, colors.accent());
        m_allItem->setText(2, QString());
        return;
    }
    m_allItem->setText(1, ok == total ? tr("All OK") : tr("%1/%2 OK").arg(ok).arg(total));
    m_allItem->setForeground(1, ok == total ? colors.success() : colors.danger());
    m_allItem->setText(2, formatDuration(m_runClock.elapsed()));
}

void MultiDeviceCommandPanel::clearResults()
{
    if (isRunning())
        return;
    m_results->setCurrentItem(m_allItem);
    releaseProcesses();
    for (const auto &run : m_runs)
        delete run->item;
    m_runs.clear();
    m_viewSerial.clear();
    updateSummary();
    renderView();
    showMessage(QString(), false);
    updateControls();
}

QString MultiDeviceCommandPanel::allOutputText() const
{
    QString text;
    text += QStringLiteral("$ %1\n").arg(m_command.text);
    text += tr("Started %1 on %n device(s)\n", nullptr, int(m_runs.size()))
                .arg(m_startedAt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    for (const auto &run : m_runs) {
        text += QLatin1Char('\n') + sectionHeader(*run) + QLatin1Char('\n');
        text += run->commandLine + QLatin1Char('\n');
        text += run->output + run->pending;
        if (!text.endsWith(QLatin1Char('\n')))
            text += QLatin1Char('\n');
        text += sectionFooter(*run) + QLatin1Char('\n');
    }
    return text;
}

void MultiDeviceCommandPanel::saveOutput()
{
    if (m_runs.empty())
        return;
    const QString fileName = QStringLiteral("adb-command-%1.txt")
                                 .arg(m_startedAt.toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Save Command Output"), QDir::home().filePath(fileName),
        tr("Text files (*.txt);;All files (*)"));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    const QByteArray data = allOutputText().toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        QMessageBox::warning(this, tr("Save Command Output"),
                             tr("Could not write the file:\n%1").arg(file.errorString()));
        return;
    }
    showMessage(tr("Output saved to %1").arg(QDir::toNativeSeparators(path)), false);
}

// ─────────────────────────────────────────────────────────────────────────────
// Command history
// ─────────────────────────────────────────────────────────────────────────────

void MultiDeviceCommandPanel::rememberCommand(const QString &text)
{
    m_history.removeAll(text);
    m_history.prepend(text);
    while (m_history.size() > kHistoryMax)
        m_history.removeLast();
    QSettings().setValue(QLatin1String(kHistoryKey), m_history);
    m_historyIndex = -1;
}

void MultiDeviceCommandPanel::stepHistory(int step)
{
    if (m_history.isEmpty())
        return;
    if (m_historyIndex == -1) {
        m_historyDraft = m_input->text();
        // The command just run stays in the box: Up then shows the one
        // before it rather than the same text again.
        if (step > 0 && m_historyDraft == m_history.first())
            m_historyIndex = 0;
    }
    const int next = qBound(-1, m_historyIndex + step, int(m_history.size()) - 1);
    if (next == m_historyIndex)
        return;
    m_historyIndex = next;
    // setText, unlike typing, does not emit textEdited: the position stays.
    m_input->setText(next == -1 ? m_historyDraft : m_history.at(next));
}

bool MultiDeviceCommandPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_input && event->type() == QEvent::KeyPress) {
        const auto *key = static_cast<QKeyEvent *>(event);
        const Qt::KeyboardModifiers mods = key->modifiers() & ~Qt::KeypadModifier;
        if (mods == Qt::NoModifier && key->key() == Qt::Key_Up) {
            stepHistory(+1);   // older
            return true;
        }
        if (mods == Qt::NoModifier && key->key() == Qt::Key_Down) {
            stepHistory(-1);   // newer, then back to what was being typed
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

int MultiDeviceCommandPanel::timeoutSeconds() const
{
    return qBound(0, m_timeout->text().trimmed().toInt(), kMaxTimeoutSeconds);
}
