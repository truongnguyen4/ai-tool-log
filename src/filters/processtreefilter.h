#ifndef PROCESSTREEFILTER_H
#define PROCESSTREEFILTER_H

#include <QSortFilterProxyModel>
#include <QStringList>

/**
 * Filters and sorts the process tree.
 *
 * Search: "thermal", "1771", "zygote | surfaceflinger". A number matches a
 * pid — any pid the process had this boot, so a pid read off an old log line
 * still finds its process — and every term matches the process name, the
 * init service and the command line. Ancestors of a match stay visible, so
 * a match is always seen in its place in the tree.
 *
 * Kernel threads (kthreadd and its children) are hidden unless asked for;
 * "issues only" keeps the processes that crashed, failed or restarted.
 *
 * Sorting compares ProcessTreeModel::SortRole; the "Not running" group stays
 * last whichever way a column is sorted.
 */
class ProcessTreeFilter : public QSortFilterProxyModel
{
    Q_OBJECT

public:
    explicit ProcessTreeFilter(QObject *parent = nullptr);

    void setSearchText(const QString &text);
    bool isSearchActive() const { return !m_terms.isEmpty(); }
    /** Whether the source row at @p sourceIndex matches the search on its own. */
    bool matchesSearch(const QModelIndex &sourceIndex) const;

    void setShowKernelThreads(bool show);
    bool showKernelThreads() const { return m_showKernelThreads; }
    void setIssuesOnly(bool on);
    bool issuesOnly() const { return m_issuesOnly; }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private:
    struct Term {
        QString text;     ///< lower case
        int     pid = -1; ///< the term as a pid, when it is a number
    };

    QVector<Term> m_terms;
    bool m_showKernelThreads = false;
    bool m_issuesOnly        = false;
};

#endif // PROCESSTREEFILTER_H
