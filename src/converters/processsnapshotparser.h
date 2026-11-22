#ifndef PROCESSSNAPSHOTPARSER_H
#define PROCESSSNAPSHOTPARSER_H

#include <QHash>
#include <QString>
#include <QStringList>

#include "processinfo.h"

/**
 * Reads the output of AdbCommand::processSnapshot() into a ProcessSnapshot.
 *
 * The command prints one section per source, each opened by a "@@TLP_<NAME>"
 * line: the clocks, `ps`, every /proc/<pid>/stat, `getprop`, and — when logs
 * were asked for — init's lines from the kernel log plus the lifecycle and
 * crash lines logcat still holds.
 *
 * Nothing here depends on adbd having been up early: /proc keeps each
 * process's start time, init keeps each service's first start time in
 * ro.boottime.*, and the logs keep what they have not yet overwritten.
 */
namespace ProcessSnapshotParser {

/** Parse everything; never fails, a section that is missing stays empty. */
ProcessSnapshot parse(const QString &output);

/**
 * The output of a command that prints "@@TLP_<NAME>" section markers: each
 * section's lines by name, blank lines dropped.
 */
QHash<QString, QStringList> sections(const QString &output);
/** A CLOCK section (uptime, wall clock, zone, boot id) into @p snapshot. */
void parseClock(const QStringList &lines, ProcessSnapshot &snapshot);

/** "SIGSEGV" for 11, or "" for a number it does not know. */
QString signalName(int signal);
/** True for the signals a process dies of when it crashes. */
bool isCrashSignal(int signal);

} // namespace ProcessSnapshotParser

#endif // PROCESSSNAPSHOTPARSER_H
