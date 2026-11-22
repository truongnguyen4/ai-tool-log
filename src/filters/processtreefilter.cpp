#include "processtreefilter.h"

#include "colorscheme.h"
#include "processtreemodel.h"

#include <QFont>

using Model = ProcessTreeModel;

ProcessTreeFilter::ProcessTreeFilter(QObject *parent)
    : QSortFilterProxyModel(parent)
{
    // A match deep in the tree keeps the path to it.
    setRecursiveFilteringEnabled(true);
    setSortRole(Model::SortRole);
    setDynamicSortFilter(true);
}

void ProcessTreeFilter::setSearchText(const QString &text)
{
    QVector<Term> terms;
    const QStringList parts = text.split(QLatin1Char('|'), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        Term term;
        term.text = part.trimmed().toLower();
        if (term.text.isEmpty())
            continue;
        bool isNumber = false;
        const int pid = term.text.toInt(&isNumber);
        if (isNumber && pid > 0)
            term.pid = pid;
        terms.append(term);
    }

    m_terms = terms;
    invalidateRowsFilter();
}

void ProcessTreeFilter::setShowKernelThreads(bool show)
{
    if (show == m_showKernelThreads)
        return;
    m_showKernelThreads = show;
    invalidateRowsFilter();
}

void ProcessTreeFilter::setIssuesOnly(bool on)
{
    if (on == m_issuesOnly)
        return;
    m_issuesOnly = on;
    invalidateRowsFilter();
}

bool ProcessTreeFilter::matchesSearch(const QModelIndex &sourceIndex) const
{
    if (m_terms.isEmpty())
        return true;
    if (sourceIndex.data(Model::GroupRole).toBool())
        return false;
    const QString text = sourceIndex.data(Model::SearchTextRole).toString();
    const QList<int> pids = sourceIndex.data(Model::PidsSeenRole).value<QList<int>>();
    for (const Term &term : m_terms) {
        if (term.pid > 0 && pids.contains(term.pid))
            return true;
        if (text.contains(term.text))
            return true;
    }
    return false;
}

bool ProcessTreeFilter::filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const
{
    const QModelIndex index = sourceModel()->index(sourceRow, 0, sourceParent);
    if (index.data(Model::GroupRole).toBool())
        return !isSearchActive() && !m_issuesOnly;   // else shown through its children
    if (!m_showKernelThreads && index.data(Model::KernelThreadRole).toBool())
        return false;
    if (m_issuesOnly && !index.data(Model::IssueRole).toBool())
        return false;
    return matchesSearch(index);
}

bool ProcessTreeFilter::lessThan(const QModelIndex &left, const QModelIndex &right) const
{
    const bool leftGroup  = left.data(Model::GroupRole).toBool();
    const bool rightGroup = right.data(Model::GroupRole).toBool();
    if (leftGroup != rightGroup) {
        // Last in either order: the view reverses this answer when descending.
        return sortOrder() == Qt::AscendingOrder ? rightGroup : leftGroup;
    }

    const QVariant a = left.data(Model::SortRole);
    const QVariant b = right.data(Model::SortRole);
    if (a.typeId() == QMetaType::LongLong && b.typeId() == QMetaType::LongLong) {
        if (a.toLongLong() != b.toLongLong())
            return a.toLongLong() < b.toLongLong();
    } else {
        const int order = QString::compare(a.toString(), b.toString(), Qt::CaseInsensitive);
        if (order != 0)
            return order < 0;
    }
    // Equal keys: by pid, so rows keep a steady order across refreshes.
    return left.data(Model::PidRole).toInt() < right.data(Model::PidRole).toInt();
}

QVariant ProcessTreeFilter::data(const QModelIndex &index, int role) const
{
    // While searching, the ancestors kept around a match are only its context:
    // they fade, and the matches keep their colours and turn bold. (The theme
    // sheet styles tree items, which overrides a model background.)
    if (isSearchActive() && (role == Qt::ForegroundRole || role == Qt::FontRole)) {
        const QModelIndex source = mapToSource(index);
        const bool match = matchesSearch(source.siblingAtColumn(Model::NameColumn));
        if (!match && role == Qt::ForegroundRole)
            return ColorScheme::instance().mutedText();
        if (match && role == Qt::FontRole && index.column() == Model::NameColumn) {
            QFont font;
            font.setBold(true);
            return font;
        }
    }
    return QSortFilterProxyModel::data(index, role);
}
