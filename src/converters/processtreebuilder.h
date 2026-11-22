#ifndef PROCESSTREEBUILDER_H
#define PROCESSTREEBUILDER_H

#include <QHash>
#include <QSet>
#include <QString>
#include <QVector>

#include "processinfo.h"

/**
 * What the Processes tab remembers between refreshes of one boot.
 *
 * Each refresh is a still picture; comparing two of them shows a service or
 * an app that came back with a new pid — a restart, even when the logs that
 * would say so were rate-limited or have already been overwritten.
 */
struct ProcessHistory {
    QString serial;
    QString bootId;
    QHash<QString, int>       lastPid;    ///< tracked key → pid at the last refresh
    QHash<QString, QSet<int>> pidsSeen;   ///< tracked key → every pid seen this boot
    QVector<ProcessEvent>     observed;   ///< restarts seen between refreshes

    void reset(const QString &newSerial, const QString &newBootId)
    {
        serial = newSerial;
        bootId = newBootId;
        lastPid.clear();
        pidsSeen.clear();
        observed.clear();
    }
};

/**
 * Turns a snapshot into the rows of the process tree.
 *
 * Every running process becomes a node; init services are matched to their
 * process through init.svc_debug_pid.*. Log events are attached to the node
 * they belong to, and a process that is gone but crashed, failed or is
 * waiting to be restarted gets a "not running" node of its own.
 *
 * Restart counts combine three sources and keep the largest:
 *   - the distinct pids one service / app had this boot (refreshes and logs),
 *   - init's "starting service" lines still in the kernel log,
 *   - ro.boottime.<service> older than the running process: at least one.
 */
namespace ProcessTreeBuilder {

/** Restarts this many times or more mark a process that is not a service. */
constexpr int kAppRestartIssueThreshold = 3;
/** A running service started this much after its first start was restarted. */
constexpr qint64 kRestartEvidenceMs = 500;

/** Build the nodes; updates @p history with what this snapshot shows. */
QVector<ProcessNode> build(const ProcessSnapshot &snapshot, ProcessHistory &history);

} // namespace ProcessTreeBuilder

#endif // PROCESSTREEBUILDER_H
