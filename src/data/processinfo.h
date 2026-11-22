#ifndef PROCESSINFO_H
#define PROCESSINFO_H

#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QVector>
#include <QtGlobal>

/**
 * What the Processes tab knows about a device's processes.
 *
 * Times are milliseconds since boot (CLOCK_BOOTTIME, the clock /proc and
 * init's ro.boottime.* use), so a process started a second after power-on
 * reads 1000 even though adbd only came up seconds later. -1 means unknown.
 */

/** One process as /proc and `ps` describe it at the moment of the snapshot. */
struct ProcessInfo {
    int     pid  = 0;
    int     ppid = 0;
    QString name;           ///< ps NAME: the process name (full, not comm's 15 chars)
    QString args;           ///< ps ARGS: the command line
    QString user;
    QString label;          ///< SELinux context
    QChar   state;          ///< R, S, D, Z, ... from /proc/<pid>/stat
    qint64  startMs = -1;   ///< since boot
    bool    kernelThread = false;
};

/** One init service, from init.svc.*, init.svc_debug_pid.* and ro.boottime.*. */
struct ServiceInfo {
    QString name;
    QString state;              ///< running, stopped, restarting, ...
    int     pid = 0;            ///< current pid; 0 when none is known
    qint64  firstStartMs = -1;  ///< ro.boottime.<name>: the FIRST start this boot
};

/** Something that happened to a process, read from a log or seen between refreshes. */
struct ProcessEvent {
    enum class Kind : quint8 {
        Started,        ///< init started a service / ActivityManager started an app
        Exited,         ///< exited with a status
        Signaled,       ///< died of a signal
        StopRequested,  ///< init sent the service a signal (stop / restart)
        Killed,         ///< ActivityManager killed it (am_kill)
        Died,           ///< ActivityManager saw it die (am_proc_died)
        JavaCrash,
        NativeCrash,
        Anr,
        CrashLoop,      ///< init: a critical / updatable process crashed repeatedly
        Restarted,      ///< seen with a new pid between two refreshes
    };
    enum class Source : quint8 { Dmesg, Events, Crash, Observed };

    Kind    kind   = Kind::Started;
    Source  source = Source::Observed;
    qint64  bootMs = -1;
    int     pid    = 0;
    int     code   = 0;     ///< exit status, or signal number
    QString process;    ///< process name, when the line gives one
    QString service;    ///< init service name, when the line gives one
    QString detail;     ///< "status 1", "signal 11 (SIGSEGV)", exception, ...
};

/** Everything one refresh read from the device. */
struct ProcessSnapshot {
    QString serial;
    QString bootId;
    qint64  uptimeMs      = -1;
    qint64  bootEpochMs   = -1;   ///< device wall clock at boot; converts boot times to clock times
    int     utcOffsetMinutes = 0; ///< the device's time zone, so clock times read as logcat prints them
    QVector<ProcessInfo>        processes;
    QHash<QString, ServiceInfo> services;
    QVector<ProcessEvent>       events;
    QVector<int>                probePids;   ///< our own shell command and its children

    bool    logsRead       = false;
    bool    dmesgReadable  = false;
    qint64  dmesgFromMs    = -1;   ///< first line still in the kernel ring buffer
    int     dmesgSuppressed = 0;   ///< "output lines suppressed due to ratelimiting"
    qint64  eventsFromMs   = -1;   ///< first lifecycle event still in logcat
    QString error;
};

/** One row of the tree: a process now running, or one that left only log traces. */
struct ProcessNode {
    ProcessInfo info;
    QString     service;          ///< init service this process runs, if any
    QString     serviceState;
    qint64      firstStartMs = -1;
    bool        notRunning   = false;   ///< not in the process table: known from logs only
    bool        uniqueName   = false;   ///< no other running process has this name
    QSet<int>   pidsSeen;             ///< every instance seen this boot, the current one included
    int         restarts    = 0;
    bool        restartsAtLeast = false;   ///< the count is a lower bound (ro.boottime evidence only)
    int         crashes     = 0;      ///< distinct instances that crashed (Java or native)
    int         anrs        = 0;
    int         failures    = 0;      ///< exits with a non-zero status, unrequested SIGKILLs
    bool        crashLoop   = false;  ///< init reported a critical crash loop
    bool        issue       = false;
    QVector<ProcessEvent> events;   ///< sorted by time

    /**
     * Stable across refreshes, and across restarts where it can be: the
     * service, else the name when only one process has it, else name and pid.
     */
    QString key() const
    {
        if (!service.isEmpty())
            return QStringLiteral("svc:") + service;
        if (notRunning)
            return QStringLiteral("gone:") + info.name;
        if (uniqueName)
            return QStringLiteral("proc:") + info.name;
        return QStringLiteral("pid:") + QString::number(info.pid) + QLatin1Char(':') + info.name;
    }
};

#endif // PROCESSINFO_H
