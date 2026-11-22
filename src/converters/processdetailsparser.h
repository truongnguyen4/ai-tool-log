#ifndef PROCESSDETAILSPARSER_H
#define PROCESSDETAILSPARSER_H

#include <QString>
#include <QStringList>

#include "processdetails.h"

/**
 * Reads the output of AdbCommand::processDetails() for the process in
 * @p request, and keeps only what is about that process:
 *
 *  - crash-buffer crashes whose pid it had or whose process name / command
 *    line is its own; identical stacks share a signature;
 *  - tombstones and ANR traces (the device already matched their command
 *    line); a tombstone of a crash still in the crash buffer is merged into it;
 *  - ActivityManager exit records of the process name;
 *  - SELinux denials in its context with one of its pids or tids — or any in
 *    its context when no other process runs in it, or with its thread name
 *    when others do. One denial in both logs (same audit serial) counts once.
 */
namespace ProcessDetailsParser {

ProcessDetails parse(const QString &output, const ProcessDetailsRequest &request);

/** "CAP_NET_ADMIN", ... for a capability mask from /proc/<pid>/status. */
QStringList capabilityNames(const QString &hexMask);
/** "SCHED_OTHER", "SCHED_FIFO", ... */
QString schedulingPolicyName(int policy);
/** A backtrace frame without the BuildId: "#01 pc 0002fa10  /vendor/lib64/x.so (f+248)". */
QString shortFrame(const QString &frame);

} // namespace ProcessDetailsParser

#endif // PROCESSDETAILSPARSER_H
