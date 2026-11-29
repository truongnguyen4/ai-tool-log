#include "multidevicecommand.h"

#include <QCoreApplication>
#include <QProcess>
#include <QSet>

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("MultiDeviceCommand", text);
}

const QString kSerialPlaceholder = QStringLiteral("{serial}");

/** adb commands that act on the host, not on one device: running them once
 *  per ticked device is pointless at best (kill-server would also cut the
 *  tool's own connections). */
bool isHostCommand(const QString &command)
{
    static const QSet<QString> kHostCommands = {
        QStringLiteral("devices"),      QStringLiteral("connect"),
        QStringLiteral("disconnect"),   QStringLiteral("pair"),
        QStringLiteral("kill-server"),  QStringLiteral("start-server"),
        QStringLiteral("version"),      QStringLiteral("help"),
        QStringLiteral("keygen"),       QStringLiteral("mdns"),
    };
    return kHostCommands.contains(command.toLower());
}

/** Global adb options that take a value (`-H host`, `-P port`, `-L socket`). */
bool optionTakesValue(const QString &option)
{
    return option == QLatin1String("-H") || option == QLatin1String("-P")
        || option == QLatin1String("-L");
}

QString quoteForDisplay(const QString &argument)
{
    if (!argument.isEmpty() && !argument.contains(QLatin1Char(' '))
        && !argument.contains(QLatin1Char('\t')) && !argument.contains(QLatin1Char('"')))
        return argument;
    QString quoted = argument;
    quoted.replace(QLatin1Char('"'), QLatin1String("\\\""));
    return QLatin1Char('"') + quoted + QLatin1Char('"');
}

} // namespace

MultiDeviceCommand MultiDeviceCommand::parse(const QString &input)
{
    MultiDeviceCommand command;
    command.text = input.trimmed();
    if (command.text.isEmpty()) {
        command.error = tr("Type a command to run.");
        return command;
    }

    const QStringList tokens = QProcess::splitCommand(command.text);
    const QString first = tokens.value(0);
    if (first.compare(QLatin1String("adb"), Qt::CaseInsensitive) != 0
        && first.compare(QLatin1String("adb.exe"), Qt::CaseInsensitive) != 0) {
        command.kind = Kind::Shell;
        command.shellCommand = command.text;
        return command;
    }

    command.kind = Kind::Adb;

    // Global options come before the adb command. The device selectors are
    // dropped (every ticked device gets its own "-s"); the rest are kept.
    QStringList options;
    int index = 1;
    while (index < tokens.size() && tokens.at(index).startsWith(QLatin1Char('-'))) {
        const QString option = tokens.at(index);
        if (option == QLatin1String("-s") || option == QLatin1String("-t")) {
            command.droppedSelectors << (option + QLatin1Char(' ') + tokens.value(index + 1)).trimmed();
            index += 2;
        } else if (option == QLatin1String("-d") || option == QLatin1String("-e")) {
            command.droppedSelectors << option;
            index += 1;
        } else if (optionTakesValue(option)) {
            options << option;
            if (index + 1 < tokens.size())
                options << tokens.at(index + 1);
            index += 2;
        } else {
            options << option;
            index += 1;
        }
    }

    const QStringList rest = tokens.mid(index);
    if (rest.isEmpty()) {
        command.error = tr("Type the adb command after \"adb\", e.g. adb root.");
        return command;
    }
    const QString subcommand = rest.first();
    if (isHostCommand(subcommand)) {
        command.error = tr("\"adb %1\" works on the host, not on one device: run it from a terminal.")
                            .arg(subcommand);
        return command;
    }
    if (rest.size() == 1 && subcommand.compare(QLatin1String("shell"), Qt::CaseInsensitive) == 0) {
        command.error = tr("Add the command for the shell to run: an interactive "
                           "\"adb shell\" cannot run here.");
        return command;
    }

    command.adbArguments = options + rest;
    return command;
}

QStringList MultiDeviceCommand::argumentsFor(const QString &serial) const
{
    QStringList arguments{QStringLiteral("-s"), serial};
    if (kind == Kind::Shell) {
        QString shell = shellCommand;
        shell.replace(kSerialPlaceholder, serial);
        arguments << QStringLiteral("shell") << shell;
        return arguments;
    }
    for (QString argument : adbArguments) {
        argument.replace(kSerialPlaceholder, serial);
        arguments << argument;
    }
    return arguments;
}

QString MultiDeviceCommand::displayFor(const QString &serial) const
{
    const QStringList arguments = argumentsFor(serial);
    QStringList shown{QStringLiteral("adb")};
    for (int i = 0; i < arguments.size(); ++i) {
        // The shell command is shown as typed: it reaches the device verbatim.
        const bool shellText = kind == Kind::Shell && i == arguments.size() - 1;
        shown << (shellText ? arguments.at(i) : quoteForDisplay(arguments.at(i)));
    }
    return shown.join(QLatin1Char(' '));
}
