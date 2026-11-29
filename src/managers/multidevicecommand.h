#ifndef MULTIDEVICECOMMAND_H
#define MULTIDEVICECOMMAND_H

#include <QString>
#include <QStringList>

/**
 * What the Devices tab's "Run Command" box runs on every ticked device.
 *
 * The text is one of:
 *  - a device shell command, given to `adb -s <serial> shell` exactly as
 *    typed: pipes, quotes and redirections reach the device's own shell;
 *  - a whole adb command line starting with "adb" (`adb install -r app.apk`,
 *    `adb root`, `adb shell getprop`): its arguments follow
 *    `adb -s <serial>`. A device selector already in it ("-s X", "-t N",
 *    "-d", "-e") is dropped, since the command goes to each ticked device.
 *
 * "{serial}" anywhere in the text becomes each device's own serial, e.g.
 * `adb pull /data/misc/x.log C:/logs/x_{serial}.log`.
 */
struct MultiDeviceCommand
{
    enum class Kind { Shell, Adb };

    Kind        kind = Kind::Shell;
    QString     text;              ///< the command as typed, trimmed
    QString     shellCommand;      ///< Shell: what the device shell runs
    QStringList adbArguments;      ///< Adb: the arguments after `adb -s <serial>`
    QStringList droppedSelectors;  ///< Adb: "-s X", "-d"… taken out of the line
    QString     error;             ///< why it cannot run; empty when it can

    bool isValid() const { return error.isEmpty(); }

    /** Read what the user typed. */
    static MultiDeviceCommand parse(const QString &text);

    /** The adb arguments that run the command on @p serial. */
    QStringList argumentsFor(const QString &serial) const;

    /** The same as a command line, for showing to the user. */
    QString displayFor(const QString &serial) const;
};

#endif // MULTIDEVICECOMMAND_H
