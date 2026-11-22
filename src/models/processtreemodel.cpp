#include "processtreemodel.h"

#include "colorscheme.h"

#include <QFont>
#include <QHash>
#include <QIcon>
#include <QPainter>
#include <QPixmap>
#include <QStringList>

#include <algorithm>
#include <limits>

namespace {

constexpr qint64 kMsPerSecond = 1000;
constexpr qint64 kMsPerMinute = 60 * kMsPerSecond;
constexpr qint64 kMsPerHour   = 60 * kMsPerMinute;
constexpr qint64 kMsPerDay    = 24 * kMsPerHour;
constexpr int    kDotSize     = 10;

/** A filled dot, the row's attention marker; cached per colour. */
QIcon dotIcon(const QColor &color)
{
    static QHash<QRgb, QIcon> cache;
    const auto it = cache.constFind(color.rgba());
    if (it != cache.cend())
        return it.value();
    QPixmap pixmap(kDotSize, kDotSize);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawEllipse(1, 1, kDotSize - 2, kDotSize - 2);
    painter.end();
    const QIcon icon(pixmap);
    cache.insert(color.rgba(), icon);
    return icon;
}

/** Crashed, failed or stuck restarting: red. Only restarted: amber. */
bool isSevere(const ProcessNode &node)
{
    return node.crashes > 0 || node.anrs > 0 || node.failures > 0 || node.crashLoop
        || node.serviceState == QLatin1String("restarting");
}

QString joinPids(const QSet<int> &pids)
{
    QList<int> sorted(pids.cbegin(), pids.cend());
    std::sort(sorted.begin(), sorted.end());
    QStringList text;
    for (int pid : std::as_const(sorted))
        text << QString::number(pid);
    return text.join(QLatin1String(", "));
}

} // namespace

ProcessTreeModel::ProcessTreeModel(QObject *parent)
    : QAbstractItemModel(parent)
{
}

void ProcessTreeModel::setNodes(QVector<ProcessNode> nodes)
{
    beginResetModel();
    m_nodes = std::move(nodes);
    rebuildItems();
    endResetModel();
}

void ProcessTreeModel::clear()
{
    setNodes({});
}

void ProcessTreeModel::rebuildItems()
{
    m_items.clear();
    m_roots.clear();
    m_groupItem  = -1;
    m_issueCount = 0;

    m_items.resize(m_nodes.size());
    QHash<int, int> itemByPid;
    for (int i = 0; i < m_nodes.size(); ++i) {
        m_items[i].node = i;
        if (!m_nodes.at(i).notRunning)
            itemByPid.insert(m_nodes.at(i).info.pid, i);
        if (m_nodes.at(i).issue)
            ++m_issueCount;
    }

    for (int i = 0; i < m_nodes.size(); ++i) {
        const ProcessNode &node = m_nodes.at(i);
        int parent = -1;
        if (node.notRunning) {
            if (m_groupItem < 0) {
                m_groupItem = m_items.size();
                m_items.append(Item());
            }
            parent = m_groupItem;
        } else {
            parent = itemByPid.value(node.info.ppid, -1);
            if (parent == i)
                parent = -1;
        }
        m_items[i].parent = parent;
    }

    for (int i = 0; i < m_items.size(); ++i) {
        const int parent = m_items.at(i).parent;
        QVector<int> &siblings = parent < 0 ? m_roots : m_items[parent].children;
        m_items[i].row = siblings.size();
        siblings.append(i);
    }
}

const ProcessNode *ProcessTreeModel::node(const QModelIndex &index) const
{
    if (!index.isValid() || index.model() != this)
        return nullptr;
    const Item &item = m_items.at(int(index.internalId()));
    return item.node >= 0 ? &m_nodes.at(item.node) : nullptr;
}

QString ProcessTreeModel::formatBootTime(qint64 ms)
{
    if (ms < 0)
        return QString();
    if (ms < kMsPerMinute)
        return QString::number(double(ms) / kMsPerSecond, 'f', 2) + QLatin1String(" s");
    if (ms < kMsPerHour)
        return QStringLiteral("%1m %2s").arg(ms / kMsPerMinute)
                                         .arg((ms % kMsPerMinute) / kMsPerSecond, 2, 10, QLatin1Char('0'));
    if (ms < kMsPerDay)
        return QStringLiteral("%1h %2m").arg(ms / kMsPerHour)
                                         .arg((ms % kMsPerHour) / kMsPerMinute, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1d %2h").arg(ms / kMsPerDay)
                                     .arg((ms % kMsPerDay) / kMsPerHour, 2, 10, QLatin1Char('0'));
}

QString ProcessTreeModel::processStateName(QChar state)
{
    switch (state.unicode()) {
    case 'R': return tr("running");
    case 'S': return tr("sleeping");
    case 'D': return tr("disk wait");
    case 'Z': return tr("zombie");
    case 'T': return tr("stopped");
    case 't': return tr("traced");
    case 'X': return tr("dead");
    case 'I': return tr("idle");
    default:  return state.isNull() ? QString() : QString(state);
    }
}

// ── QAbstractItemModel ──────────────────────────────────────────────────────

QModelIndex ProcessTreeModel::index(int row, int column, const QModelIndex &parent) const
{
    if (column < 0 || column >= ColumnCount)
        return QModelIndex();
    const QVector<int> &list = parent.isValid()
                             ? m_items.at(int(parent.internalId())).children : m_roots;
    if (row < 0 || row >= list.size())
        return QModelIndex();
    return createIndex(row, column, quintptr(list.at(row)));
}

QModelIndex ProcessTreeModel::parent(const QModelIndex &child) const
{
    if (!child.isValid())
        return QModelIndex();
    const int parent = m_items.at(int(child.internalId())).parent;
    if (parent < 0)
        return QModelIndex();
    return createIndex(m_items.at(parent).row, 0, quintptr(parent));
}

int ProcessTreeModel::rowCount(const QModelIndex &parent) const
{
    if (parent.column() > 0)
        return 0;
    return parent.isValid() ? m_items.at(int(parent.internalId())).children.size()
                            : m_roots.size();
}

int ProcessTreeModel::columnCount(const QModelIndex &) const
{
    return ColumnCount;
}

QVariant ProcessTreeModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return QVariant();
    const Item &item = m_items.at(int(index.internalId()));
    const int column = index.column();
    const ProcessNode *node = item.node >= 0 ? &m_nodes.at(item.node) : nullptr;

    switch (role) {
    case Qt::DisplayRole:
        return displayData(item, column);
    case Qt::ToolTipRole:
        return toolTipData(item, column);
    case Qt::ForegroundRole:
        return foregroundData(item, column);
    case Qt::FontRole:
        if (column == NameColumn && (!node || node->issue)) {
            QFont font;
            font.setBold(true);
            return font;
        }
        return QVariant();
    case Qt::DecorationRole:
        if (column == NameColumn && node && node->issue) {
            const ColorScheme &colors = ColorScheme::instance();
            return dotIcon(isSevere(*node) ? colors.danger() : colors.warning());
        }
        return QVariant();
    case Qt::TextAlignmentRole:
        if (column == PidColumn || column == StartedColumn || column == RestartsColumn)
            return QVariant(Qt::AlignRight | Qt::AlignVCenter);
        return QVariant();
    case SortRole:
        return sortData(item, column);
    case KeyRole:
        return node ? node->key() : QStringLiteral("group:not-running");
    case PidRole:
        return node ? node->info.pid : 0;
    case IssueRole:
        return node && node->issue;
    case KernelThreadRole:
        return node && node->info.kernelThread;
    case NotRunningRole:
        return node && node->notRunning;
    case GroupRole:
        return node == nullptr;
    case SearchTextRole:
        if (!node)
            return QString();
        return (node->info.name + QLatin1Char('\n') + node->service + QLatin1Char('\n')
                + node->info.args).toLower();
    case PidsSeenRole: {
        if (!node)
            return QVariant();
        QList<int> pids(node->pidsSeen.cbegin(), node->pidsSeen.cend());
        if (node->info.pid > 0 && !pids.contains(node->info.pid))
            pids.append(node->info.pid);
        std::sort(pids.begin(), pids.end());
        return QVariant::fromValue(pids);
    }
    default:
        return QVariant();
    }
}

QVariant ProcessTreeModel::displayData(const Item &item, int column) const
{
    if (item.node < 0)
        return column == NameColumn ? tr("Not running — known from logs (%1)").arg(item.children.size())
                                    : QVariant();
    const ProcessNode &n = m_nodes.at(item.node);

    switch (column) {
    case NameColumn:
        return n.info.name.isEmpty() ? tr("(pid %1)").arg(n.info.pid) : n.info.name;
    case PidColumn:
        if (n.notRunning)
            return n.info.pid > 0 ? QStringLiteral("(%1)").arg(n.info.pid) : QString();
        return n.info.pid;
    case ServiceColumn:
        return n.service;
    case StartedColumn:
        return n.notRunning ? QString() : formatBootTime(n.info.startMs);
    case RestartsColumn:
        if (n.restarts == 0)
            return QString();
        return n.restartsAtLeast ? QStringLiteral("≥%1").arg(n.restarts) : QString::number(n.restarts);
    case CrashesColumn: {
        QStringList parts;
        if (n.crashes > 0)
            parts << QString::number(n.crashes);
        if (n.anrs > 0)
            parts << tr("ANR %1").arg(n.anrs);
        if (n.failures > 0)
            parts << tr("failed %1").arg(n.failures);
        if (n.crashLoop)
            parts << tr("loop");
        return parts.join(QStringLiteral(" · "));
    }
    case StateColumn:
        if (!n.service.isEmpty() && !n.serviceState.isEmpty())
            return n.serviceState;
        return n.notRunning ? tr("not running") : processStateName(n.info.state);
    case UserColumn:
        return n.info.user;
    case LabelColumn:
        return n.info.label;
    default:
        return QVariant();
    }
}

QVariant ProcessTreeModel::toolTipData(const Item &item, int column) const
{
    if (item.node < 0)
        return tr("Processes that are not running now but crashed, failed, or are\n"
                  "waiting for init to restart them, as the logs on the device tell.");
    const ProcessNode &n = m_nodes.at(item.node);

    switch (column) {
    case NameColumn: {
        QStringList lines;
        lines << n.info.name;
        if (!n.info.args.isEmpty() && n.info.args != n.info.name)
            lines << n.info.args;
        if (!n.service.isEmpty())
            lines << tr("init service: %1 (%2)").arg(n.service, n.serviceState);
        if (n.notRunning)
            lines << tr("Not running now — known from the logs on the device.");
        return lines.join(QLatin1Char('\n'));
    }
    case StartedColumn:
        if (n.notRunning || n.info.startMs < 0)
            return QVariant();
        if (n.firstStartMs >= 0 && n.info.startMs - n.firstStartMs > 0)
            return tr("This instance started %1 after boot.\ninit first started the service %2 after boot.")
                .arg(formatBootTime(n.info.startMs), formatBootTime(n.firstStartMs));
        return tr("Started %1 after boot (/proc/%2/stat).").arg(formatBootTime(n.info.startMs)).arg(n.info.pid);
    case RestartsColumn:
        if (n.restarts == 0)
            return QVariant();
        if (n.restartsAtLeast)
            return tr("init first started this service %1 after boot, but the running\n"
                      "process started %2 after boot: it was restarted at least once.\n"
                      "The kernel log no longer reaches back far enough to count how often.")
                .arg(formatBootTime(n.firstStartMs), formatBootTime(n.info.startMs));
        return tr("Started %1 times this boot.\nPids seen: %2")
            .arg(n.restarts + 1).arg(joinPids(n.pidsSeen));
    case CrashesColumn:
        if (n.crashes + n.anrs + n.failures == 0 && !n.crashLoop)
            return QVariant();
        return tr("Crashes (Java or native): %1\nANRs: %2\nExits with an error or an unexpected SIGKILL: %3%4")
            .arg(n.crashes).arg(n.anrs).arg(n.failures)
            .arg(n.crashLoop ? tr("\ninit reported a crash loop") : QString());
    default:
        return QVariant();
    }
}

QVariant ProcessTreeModel::sortData(const Item &item, int column) const
{
    if (item.node < 0)
        return QVariant();
    const ProcessNode &n = m_nodes.at(item.node);

    switch (column) {
    case NameColumn:     return n.info.name.toLower();
    case PidColumn:      return qint64(n.info.pid);
    case ServiceColumn:  return n.service.toLower();
    case StartedColumn:
        return n.notRunning ? std::numeric_limits<qint64>::max() : n.info.startMs;
    case RestartsColumn: return qint64(n.restarts);
    case CrashesColumn:
        return qint64(n.crashes) * 1000000 + qint64(n.anrs) * 1000 + n.failures;
    default:
        return displayData(item, column).toString().toLower();
    }
}

QVariant ProcessTreeModel::foregroundData(const Item &item, int column) const
{
    const ColorScheme &colors = ColorScheme::instance();
    if (item.node < 0)
        return colors.mutedText();
    const ProcessNode &n = m_nodes.at(item.node);

    if (n.issue && (column == NameColumn || column == RestartsColumn
                    || column == CrashesColumn || column == StateColumn))
        return isSevere(n) ? colors.danger() : colors.warning();
    if (n.info.kernelThread || n.notRunning)
        return colors.mutedText();
    return QVariant();
}

QVariant ProcessTreeModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal)
        return QVariant();
    if (role == Qt::DisplayRole) {
        switch (section) {
        case NameColumn:     return tr("Process");
        case PidColumn:      return tr("PID");
        case ServiceColumn:  return tr("Service");
        case StartedColumn:  return tr("Started");
        case RestartsColumn: return tr("Restarts");
        case CrashesColumn:  return tr("Crashes");
        case StateColumn:    return tr("State");
        case UserColumn:     return tr("User");
        case LabelColumn:    return tr("SELinux");
        default:             return QVariant();
        }
    }
    if (role == Qt::ToolTipRole) {
        switch (section) {
        case NameColumn:
            return tr("Each process sits under its parent. Most native services hang\n"
                      "off init (pid 1); apps hang off a zygote.");
        case ServiceColumn:
            return tr("The init service this process runs (init.svc_debug_pid.*).");
        case StartedColumn:
            return tr("Time since boot when the running instance started, from\n"
                      "/proc/<pid>/stat: exact even for processes that started long\n"
                      "before adbd. Sort by it to see the boot order.");
        case RestartsColumn:
            return tr("How many times the process started again this boot: new pids\n"
                      "seen between refreshes, init's lines in the kernel log, app\n"
                      "starts in logcat. \"≥1\": ro.boottime shows a restart but the\n"
                      "logs no longer say how many.");
        case CrashesColumn:
            return tr("Java and native crashes (logcat crash buffer, am_crash, init's\n"
                      "kernel log lines), ANRs, and exits with an error.");
        case StateColumn:
            return tr("init's state for services (running, restarting, stopped),\n"
                      "else the kernel's process state.");
        default:
            return QVariant();
        }
    }
    return QVariant();
}
