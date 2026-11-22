#ifndef PROCESSTREEMODEL_H
#define PROCESSTREEMODEL_H

#include <QAbstractItemModel>
#include <QVector>

#include "processinfo.h"

/**
 * The process tree: every process under its parent, from init (pid 1) and
 * kthreadd (pid 2) down, plus a "Not running" group for processes that
 * crashed, failed or wait for init to restart them.
 *
 * Rows are rebuilt from scratch on each refresh — a few hundred of them — so
 * the view keeps its expansion and selection by ProcessNode::key().
 */
class ProcessTreeModel : public QAbstractItemModel
{
    Q_OBJECT

public:
    enum Column {
        NameColumn,
        PidColumn,
        ServiceColumn,
        StartedColumn,
        RestartsColumn,
        CrashesColumn,
        StateColumn,
        UserColumn,
        LabelColumn,
        ColumnCount
    };

    enum Role {
        SortRole = Qt::UserRole + 1,   ///< a number for numeric columns, else text
        KeyRole,                       ///< ProcessNode::key()
        PidRole,
        IssueRole,                     ///< bool: needs attention
        KernelThreadRole,
        NotRunningRole,
        GroupRole,                     ///< bool: the "Not running" group row
        SearchTextRole,                ///< lower-case name, service and command line
        PidsSeenRole,                  ///< QList<int>: every pid this process had this boot
    };

    explicit ProcessTreeModel(QObject *parent = nullptr);

    void setNodes(QVector<ProcessNode> nodes);
    void clear();

    /** The node behind @p index, or nullptr for the group row and invalid indexes. */
    const ProcessNode *node(const QModelIndex &index) const;
    const QVector<ProcessNode> &nodes() const { return m_nodes; }
    int issueCount() const { return m_issueCount; }

    /** "5.31 s", "12m 05s", "5h 43m", "3d 05h" — time since boot. */
    static QString formatBootTime(qint64 ms);
    /** "running", "sleeping", ... for a /proc state letter. */
    static QString processStateName(QChar state);

    // QAbstractItemModel
    QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;

private:
    /** A row: a node, or the group (node == -1). */
    struct Item {
        int node   = -1;
        int parent = -1;   ///< item index, -1 at the top level
        int row    = 0;    ///< position under the parent
        QVector<int> children;
    };

    void rebuildItems();
    QVariant displayData(const Item &item, int column) const;
    QVariant toolTipData(const Item &item, int column) const;
    QVariant sortData(const Item &item, int column) const;
    QVariant foregroundData(const Item &item, int column) const;

    QVector<ProcessNode> m_nodes;
    QVector<Item>        m_items;
    QVector<int>         m_roots;
    int                  m_groupItem  = -1;
    int                  m_issueCount = 0;
};

#endif // PROCESSTREEMODEL_H
