#ifndef PROCESSDETAILS_H
#define PROCESSDETAILS_H

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

/**
 * What the Processes tab reads about ONE process when it is selected, on top
 * of the tree: why it died (crash stacks, tombstones, ANR traces, the exit
 * records ActivityManager keeps), what SELinux denied it, and what it is
 * doing now (/proc/<pid>: state, memory, CPU, threads, kernel stacks).
 *
 * Read once per selection (AdbCommand::processDetails), never by Live.
 */

/** What to read: the selected process as the tree knows it. */
struct ProcessDetailsRequest {
    QString   key;              ///< ProcessNode::key(), to match the answer to the selection
    int       pid = 0;          ///< the running instance; 0 when not running
    QString   name;
    QString   args;             ///< command line, as tombstones and ANR traces name it
    QString   label;            ///< SELinux context; "" when unknown
    bool      labelShared = false;   ///< other processes run in the same context
    QSet<int> pids;             ///< every pid it had this boot
    QStringList comms;          ///< its name as a 15-character thread name
    bool      app = false;      ///< ActivityManager keeps exit records for it
    bool      kernelThread = false;
};

/** One thread of the process, from /proc/<pid>/task/<tid>. */
struct ThreadSample {
    int     tid = 0;
    QString name;
    QChar   state;
    qint64  cpuTicks = 0;         ///< utime + stime since it started, in 10 ms ticks
    double  cpuNowPercent = -1;   ///< of one core over the sample; -1 unknown
    int     priority = 0;
    int     nice = 0;
    int     rtPriority = 0;
    int     policy = 0;
    int     lastCpu = -1;
    QString wchan;
    QStringList kernelStack;
};

/** One mapped object (library, file, [anon:...] region) and the memory it holds. */
struct MemoryMapping {
    QString name;
    qint64  pssKb          = 0;
    qint64  rssKb          = 0;
    qint64  privateDirtyKb = 0;
    qint64  privateCleanKb = 0;
    qint64  swapKb         = 0;
    int     count          = 0;   ///< how many mappings of it
};

/** A crash, native crash or ANR, with the stack that explains it. */
struct CrashReport {
    enum class Kind : quint8 { Java, Native, Anr };
    enum class Origin : quint8 { CrashBuffer, Tombstone, AnrTrace };

    Kind    kind   = Kind::Java;
    Origin  origin = Origin::CrashBuffer;
    qint64  epochMs = -1;
    int     pid = 0;
    int     tid = 0;
    QString title;          ///< exception, "signal 11 (SIGSEGV) …", ANR subject
    QStringList lines;      ///< abort message, cause, stack / backtrace
    QString signature;      ///< identical crashes share it
    QString file;           ///< tombstone or ANR trace on the device
    bool    earlierBoot = false;
};

/** One ApplicationExitInfo: why ActivityManager says the process ended. */
struct ExitRecord {
    qint64  epochMs = -1;
    QString time;           ///< as dumpsys prints it, device local time
    int     pid = 0;
    QString reason;         ///< "APP CRASH(EXCEPTION)", "LOW_MEMORY", ...
    int     reasonCode = 0;
    QString subreason;
    int     status = 0;
    int     importance = 0;
    QString rss;
    QString description;
    bool    earlierBoot = false;
};

/** One "avc: denied" line about the process. */
struct SelinuxDenial {
    qint64  epochMs = -1;
    qint64  bootMs  = -1;   ///< kernel-log lines carry boot time only
    quint64 serial  = 0;    ///< audit serial: the same denial in two logs
    int     pid = 0;
    QString comm;
    QString perms;          ///< "read write"
    QString scontext;
    QString tcontext;
    QString tclass;
    QString target;         ///< name= / path= / dev= / ino= ...
    bool    permissive = false;
    QString raw;
};

struct ProcessDetails {
    ProcessDetailsRequest request;
    QString error;

    qint64  uptimeMs    = -1;
    qint64  bootEpochMs = -1;
    int     utcOffsetMinutes = 0;

    // ── Runtime ─────────────────────────────────────────────────────────────
    bool    running = false;           ///< /proc/<pid> was there
    QHash<QString, QString> status;    ///< /proc/<pid>/status
    QStringList stat;                  ///< /proc/<pid>/stat after "(comm)": state is [0]
    int     oomScoreAdj = 0;
    int     oomScore    = -1;
    bool    haveOom     = false;
    QStringList cgroups;
    int     openFiles   = -1;
    double  sampleSeconds = 0;
    double  cpuNowPercent = -1;
    QVector<ThreadSample> threads;
    QStringList kernelStack;           ///< of the main thread
    QString wchan;

    // ── RAM ─────────────────────────────────────────────────────────────────
    QHash<QString, qint64> rollupKb;   ///< /proc/<pid>/smaps_rollup: Pss, Rss, Private_Dirty, ...
    QVector<MemoryMapping> mappings;   ///< largest PSS first
    QString mappingSource;             ///< "showmap" or "smaps"; "" when not read
    qint64  dmabufRssKb = -1;          ///< graphics / camera buffers it holds; -1 not measured
    qint64  dmabufPssKb = -1;
    QStringList meminfo;               ///< `dumpsys meminfo <pid>`, as Android prints it
    QHash<QString, qint64> systemKb;   ///< /proc/meminfo: MemTotal, MemAvailable, SwapTotal, SwapFree
    QStringList pressure;              ///< /proc/pressure/memory

    // ── Crash ───────────────────────────────────────────────────────────────
    QVector<CrashReport> crashes;      ///< oldest first
    QVector<ExitRecord>  exits;        ///< newest first
    bool    exitsRead = false;

    // ── SELinux ─────────────────────────────────────────────────────────────
    QString selinuxMode;               ///< Enforcing / Permissive
    QVector<SelinuxDenial> denials;    ///< oldest first
};

#endif // PROCESSDETAILS_H
