#include "processtimelineview.h"

#include "colorscheme.h"
#include "components/palette.h"
#include "processtreemodel.h"

#include <QContextMenuEvent>
#include <QFontMetrics>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace {

constexpr int    kLabelWidth   = 300;   ///< frozen name column
constexpr int    kHeaderHeight = 56;    ///< time axis + milestone labels
constexpr int    kRowHeight    = 20;
constexpr int    kTickSpacing  = 110;   ///< aimed-for pixels between axis ticks
constexpr int    kPidWidth     = 56;
/** Content wider than this many pixels would overflow the scroll bar. */
constexpr double kMaxContentPx = 1.0e9;
constexpr double kMinMsPerPx   = 0.2;
constexpr double kZoomStep     = 1.25;
/** Processes started this soon after boot belong to the boot. */
constexpr qint64 kBootWindowMs = 90000;
/** A first start this much before the running instance means a restart. */
constexpr qint64 kRestartGapMs = 500;

/** Axis steps, in ms: the first that leaves about kTickSpacing between ticks. */
constexpr qint64 kTickSteps[] = {
    1, 2, 5, 10, 20, 50, 100, 200, 500,
    1000, 2000, 5000, 10000, 15000, 30000,
    60000, 120000, 300000, 600000, 900000, 1800000,
    3600000, 7200000, 10800000, 21600000, 43200000, 86400000,
};

QString tickLabel(qint64 ms, qint64 step)
{
    if (step < 1000)
        return QString::number(double(ms) / 1000.0, 'f', step < 10 ? 3 : step < 100 ? 2 : 1)
             + QLatin1String(" s");
    if (ms < 60000)
        return QString::number(ms / 1000) + QLatin1String(" s");
    return ProcessTreeModel::formatBootTime(ms);
}

QColor withAlpha(QColor color, int alpha)
{
    color.setAlpha(alpha);
    return color;
}

} // namespace

ProcessTimelineView::ProcessTimelineView(QWidget *parent)
    : QAbstractScrollArea(parent)
{
    setObjectName(QStringLiteral("processTimelineView"));
    setMouseTracking(true);
    viewport()->setMouseTracking(true);
    horizontalScrollBar()->setSingleStep(40);
    verticalScrollBar()->setSingleStep(kRowHeight);
    connect(&ColorScheme::instance(), &ColorScheme::modeChanged,
            viewport(), qOverload<>(&QWidget::update));
}

void ProcessTimelineView::setData(QVector<Row> rows, QVector<Milestone> milestones, qint64 nowMs)
{
    m_rows       = std::move(rows);
    m_milestones = std::move(milestones);
    m_nowMs      = qMax<qint64>(1, nowMs);
    updateScrollBars();
    applyFit();
    viewport()->update();
}

void ProcessTimelineView::setSelectedKey(const QString &key)
{
    m_selectedKey = key;
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).key != key)
            continue;
        const int top    = i * kRowHeight;
        const int height = viewport()->height() - kHeaderHeight;
        QScrollBar *bar = verticalScrollBar();
        if (top < bar->value())
            bar->setValue(top);
        else if (top + kRowHeight > bar->value() + height)
            bar->setValue(top + kRowHeight - height);
        break;
    }
    viewport()->update();
}

void ProcessTimelineView::fitBoot()
{
    m_fit = Fit::Boot;
    applyFit();
}

void ProcessTimelineView::fitAll()
{
    m_fit = Fit::All;
    applyFit();
}

// ── Geometry ────────────────────────────────────────────────────────────────

int ProcessTimelineView::plotLeft() const
{
    return kLabelWidth;
}

int ProcessTimelineView::plotWidth() const
{
    return qMax(1, viewport()->width() - kLabelWidth - 8);
}

double ProcessTimelineView::timeToX(qint64 ms) const
{
    return plotLeft() + double(ms) / m_msPerPixel - horizontalScrollBar()->value();
}

qint64 ProcessTimelineView::xToTime(double x) const
{
    return qint64((x - plotLeft() + horizontalScrollBar()->value()) * m_msPerPixel);
}

int ProcessTimelineView::rowAt(int y) const
{
    if (y < kHeaderHeight)
        return -1;
    const int row = (y - kHeaderHeight + verticalScrollBar()->value()) / kRowHeight;
    return row < m_rows.size() ? row : -1;
}

qint64 ProcessTimelineView::bootEndMs() const
{
    // The last start of the boot: milestones and anything started early on.
    qint64 end = 0;
    for (const Milestone &m : m_milestones)
        end = qMax(end, m.ms);
    for (const Row &row : m_rows) {
        if (!row.notRunning && row.startMs >= 0 && row.startMs <= kBootWindowMs)
            end = qMax(end, row.startMs);
    }
    if (end <= 0)
        end = qMin<qint64>(m_nowMs, kBootWindowMs);
    return qMin(m_nowMs, qint64(end * 1.08) + 500);
}

void ProcessTimelineView::applyFit()
{
    if (m_fit == Fit::None)
        return;
    const qint64 span = m_fit == Fit::Boot ? bootEndMs() : m_nowMs;
    m_msPerPixel = qMax(kMinMsPerPx, double(qMax<qint64>(span, 1)) / plotWidth());
    updateScrollBars();
    horizontalScrollBar()->setValue(0);
    viewport()->update();
}

void ProcessTimelineView::setScale(double msPerPixel, qint64 anchorMs, double anchorX)
{
    const double floor = qMax(kMinMsPerPx, double(m_nowMs) / kMaxContentPx);
    const double ceiling = qMax(floor, double(m_nowMs) / plotWidth());
    m_msPerPixel = std::clamp(msPerPixel, floor, ceiling);
    updateScrollBars();
    // Keep the time under the pointer where it was.
    horizontalScrollBar()->setValue(int(std::lround(double(anchorMs) / m_msPerPixel
                                                    - (anchorX - plotLeft()))));
    viewport()->update();
}

void ProcessTimelineView::updateScrollBars()
{
    const double contentWidth = std::min(kMaxContentPx, double(m_nowMs) / m_msPerPixel);
    QScrollBar *h = horizontalScrollBar();
    h->setRange(0, qMax(0, int(contentWidth) - plotWidth()));
    h->setPageStep(plotWidth());

    const int contentHeight = int(m_rows.size()) * kRowHeight;
    const int visible = qMax(1, viewport()->height() - kHeaderHeight);
    QScrollBar *v = verticalScrollBar();
    v->setRange(0, qMax(0, contentHeight - visible));
    v->setPageStep(visible);
}

// ── Events ──────────────────────────────────────────────────────────────────

void ProcessTimelineView::resizeEvent(QResizeEvent *event)
{
    QAbstractScrollArea::resizeEvent(event);
    updateScrollBars();
    applyFit();
}

void ProcessTimelineView::scrollContentsBy(int, int)
{
    viewport()->update();
}

void ProcessTimelineView::wheelEvent(QWheelEvent *event)
{
    const int delta = event->angleDelta().y() != 0 ? event->angleDelta().y()
                                                   : event->angleDelta().x();
    if (event->modifiers() & Qt::ControlModifier) {
        const double x = qMax<double>(plotLeft(), event->position().x());
        const qint64 anchor = xToTime(x);
        m_fit = Fit::None;
        setScale(delta > 0 ? m_msPerPixel / kZoomStep : m_msPerPixel * kZoomStep, anchor, x);
        event->accept();
        return;
    }
    if (event->modifiers() & Qt::ShiftModifier) {
        QScrollBar *h = horizontalScrollBar();
        h->setValue(h->value() - delta);
        event->accept();
        return;
    }
    QAbstractScrollArea::wheelEvent(event);
}

void ProcessTimelineView::mousePressEvent(QMouseEvent *event)
{
    const int row = rowAt(int(event->position().y()));
    if (row < 0) {
        QAbstractScrollArea::mousePressEvent(event);
        return;
    }
    m_selectedKey = m_rows.at(row).key;
    viewport()->update();
    emit rowActivated(m_selectedKey);
}

void ProcessTimelineView::contextMenuEvent(QContextMenuEvent *event)
{
    const int row = rowAt(event->pos().y());
    if (row < 0)
        return;
    m_selectedKey = m_rows.at(row).key;
    viewport()->update();
    emit rowActivated(m_selectedKey);
    emit rowContextMenuRequested(m_selectedKey, event->globalPos());
}

bool ProcessTimelineView::viewportEvent(QEvent *event)
{
    if (event->type() != QEvent::ToolTip)
        return QAbstractScrollArea::viewportEvent(event);

    auto *help = static_cast<QHelpEvent *>(event);
    QString text;
    if (help->pos().y() < kHeaderHeight) {
        // Milestones near the pointer: their labels may have been crowded out.
        const qint64 at = xToTime(help->pos().x());
        const qint64 slack = qint64(6 * m_msPerPixel);
        QStringList near;
        for (const Milestone &m : m_milestones) {
            if (std::abs(m.ms - at) <= slack)
                near << tr("%1 first started %2 after boot").arg(m.name, ProcessTreeModel::formatBootTime(m.ms));
        }
        text = near.join(QLatin1Char('\n'));
    } else {
        const int row = rowAt(help->pos().y());
        if (row >= 0) {
            text = m_rows.at(row).tooltip;
            if (help->pos().x() >= plotLeft())
                text += tr("\n\nPointer: %1 after boot")
                            .arg(ProcessTreeModel::formatBootTime(qMax<qint64>(0, xToTime(help->pos().x()))));
        }
    }
    if (text.isEmpty())
        QToolTip::hideText();
    else
        QToolTip::showText(help->globalPos(), text, viewport());
    return true;
}

// ── Painting ────────────────────────────────────────────────────────────────

void ProcessTimelineView::paintEvent(QPaintEvent *)
{
    const UiComponents::Palette &pal = ColorScheme::instance().palette();
    const QColor background(pal.surface);
    const QColor panel(pal.surfaceMuted);
    const QColor border(pal.border);
    const QColor text(pal.text);
    const QColor muted(pal.textMuted);
    const QColor accent(pal.accent);
    const QColor info(pal.info);
    const QColor danger(pal.danger);
    const QColor warning(pal.warning);
    const QColor selected(pal.accentSubtle);
    const QColor selectedText(pal.accentSubtleText);

    QPainter p(viewport());
    p.setRenderHint(QPainter::Antialiasing);
    const int width  = viewport()->width();
    const int height = viewport()->height();
    const int left   = plotLeft();
    const QRect plot(left, kHeaderHeight, width - left, height - kHeaderHeight);
    p.fillRect(viewport()->rect(), background);

    if (m_rows.isEmpty()) {
        p.setPen(muted);
        p.drawText(viewport()->rect(), Qt::AlignCenter, tr("No processes to show"));
        return;
    }

    const qint64 viewStart = qMax<qint64>(0, xToTime(left));
    const qint64 viewEnd   = xToTime(width);
    const int    scrollY   = verticalScrollBar()->value();
    const int    firstRow  = scrollY / kRowHeight;
    const int    lastRow   = qMin(int(m_rows.size()) - 1,
                                  (scrollY + height - kHeaderHeight) / kRowHeight + 1);

    // Axis step.
    qint64 step = kTickSteps[std::size(kTickSteps) - 1];
    for (qint64 candidate : kTickSteps) {
        if (candidate / m_msPerPixel >= kTickSpacing) {
            step = candidate;
            break;
        }
    }

    // ── Plot: shading, grid, milestones, rows ───────────────────────────────
    p.save();
    p.setClipRect(plot);

    // Before adbd: nothing here was seen live; /proc remembers the start times.
    for (const Milestone &m : m_milestones) {
        if (m.name == QLatin1String("adbd") && m.ms > 0) {
            const double x0 = std::max<double>(left, timeToX(0));
            const double x1 = timeToX(m.ms);
            if (x1 > x0)
                p.fillRect(QRectF(x0, kHeaderHeight, x1 - x0, height - kHeaderHeight),
                           withAlpha(accent, 22));
        }
    }

    p.setPen(QPen(withAlpha(border, 140), 1));
    for (qint64 t = (viewStart / step) * step; t <= viewEnd; t += step) {
        const double x = timeToX(t);
        p.drawLine(QPointF(x, kHeaderHeight), QPointF(x, height));
    }

    for (int i = firstRow; i <= lastRow; ++i) {
        const Row &row = m_rows.at(i);
        const int y = kHeaderHeight + i * kRowHeight - scrollY;
        const QRectF lane(left, y, width - left, kRowHeight);
        if (row.key == m_selectedKey)
            p.fillRect(lane, selected);
        else if (i % 2)
            p.fillRect(lane, withAlpha(panel, 160));

        QColor color = row.kind == RowKind::Service ? accent
                     : row.kind == RowKind::App     ? info
                     : muted;
        if (row.kind == RowKind::Kernel || row.kind == RowKind::Other)
            color = withAlpha(color, row.kind == RowKind::Kernel ? 90 : 150);
        if (row.severity == 2)
            color = danger;
        else if (row.severity == 1)
            color = warning;

        const double mid = y + kRowHeight / 2.0;
        if (!row.notRunning && row.startMs >= 0) {
            // An earlier instance: init's first start, then the running one.
            if (row.firstStartMs >= 0 && row.startMs - row.firstStartMs > kRestartGapMs) {
                const double fx = timeToX(row.firstStartMs);
                p.setPen(QPen(warning, 1.5, Qt::DashLine));
                p.drawLine(QPointF(fx, mid), QPointF(timeToX(row.startMs), mid));
                p.setPen(Qt::NoPen);
                p.setBrush(warning);
                p.drawEllipse(QPointF(fx, mid), 3, 3);
            }
            const double x0 = timeToX(row.startMs);
            const double x1 = timeToX(m_nowMs);
            QPainterPath bar;
            bar.addRoundedRect(QRectF(x0, y + 5, std::max(3.0, x1 - x0), kRowHeight - 10), 2, 2);
            p.fillPath(bar, color);
        } else if (!row.marks.isEmpty()) {
            // Gone: a thin trace from its first to its last known event.
            qint64 first = row.marks.first().ms, last = first;
            for (const Mark &m : row.marks) {
                first = qMin(first, m.ms);
                last  = qMax(last, m.ms);
            }
            p.setPen(QPen(withAlpha(color, 160), 2));
            p.drawLine(QPointF(timeToX(first), mid), QPointF(timeToX(last), mid));
        }

        for (const Mark &m : row.marks) {
            if (m.ms < 0)
                continue;
            const double x = timeToX(m.ms);
            if (x < left - 6 || x > width + 6)
                continue;
            switch (m.kind) {
            case MarkKind::Crash:
                p.setPen(QPen(background, 1.5));
                p.setBrush(danger);
                p.drawEllipse(QPointF(x, mid), 4.5, 4.5);
                break;
            case MarkKind::Anr:
                p.setPen(QPen(danger, 2));
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(QPointF(x, mid), 4, 4);
                break;
            case MarkKind::Restart:
                p.setPen(QPen(warning, 2.5));
                p.drawLine(QPointF(x, y + 2), QPointF(x, y + kRowHeight - 2));
                break;
            case MarkKind::Start:
                p.setPen(QPen(withAlpha(text, 170), 1.5));
                p.drawLine(QPointF(x, y + 4), QPointF(x, y + kRowHeight - 4));
                break;
            case MarkKind::Exit:
                p.setPen(QPen(muted, 1.5));
                p.drawLine(QPointF(x - 3, mid - 3), QPointF(x + 3, mid + 3));
                p.drawLine(QPointF(x - 3, mid + 3), QPointF(x + 3, mid - 3));
                break;
            }
        }

        // Nothing of the row in view: say where it is, so an empty lane is not
        // taken for "nothing happened".
        QString hint;
        bool hintOnRight = true;
        if (!row.notRunning && row.startMs > viewEnd) {
            hint = QStringLiteral("→ ") + ProcessTreeModel::formatBootTime(row.startMs);
        } else if (row.notRunning && !row.marks.isEmpty()) {
            qint64 first = std::numeric_limits<qint64>::max(), last = -1;
            for (const Mark &m : row.marks) {
                first = qMin(first, m.ms);
                last  = qMax(last, m.ms);
            }
            if (first > viewEnd) {
                hint = QStringLiteral("→ ") + ProcessTreeModel::formatBootTime(first);
            } else if (last >= 0 && last < viewStart) {
                hint = QStringLiteral("← ") + ProcessTreeModel::formatBootTime(last);
                hintOnRight = false;
            }
        }
        if (!hint.isEmpty()) {
            const QFontMetrics hintMetrics(p.font());
            const double w = hintMetrics.horizontalAdvance(hint) + 14;
            const QRectF box(hintOnRight ? width - w - 6 : left + 6, y + 2, w, kRowHeight - 4);
            p.setPen(QPen(withAlpha(color, 200), 1));
            p.setBrush(panel);
            p.drawRoundedRect(box, 4, 4);
            p.setPen(text);
            p.drawText(box, Qt::AlignCenter, hint);
        }
    }

    // Milestone lines over the rows.
    for (const Milestone &m : m_milestones) {
        const double x = timeToX(m.ms);
        const bool adbd = m.name == QLatin1String("adbd");
        p.setPen(QPen(adbd ? accent : withAlpha(text, 110), adbd ? 1.5 : 1, Qt::DashLine));
        p.drawLine(QPointF(x, kHeaderHeight), QPointF(x, height));
    }
    p.restore();

    // ── Header: axis and milestone labels ───────────────────────────────────
    p.fillRect(QRect(0, 0, width, kHeaderHeight), panel);
    p.setPen(QPen(border, 1));
    p.drawLine(0, kHeaderHeight - 1, width, kHeaderHeight - 1);

    QFont small = font();
    small.setPointSizeF(qMax(7.0, small.pointSizeF() - 1));
    p.setFont(small);
    const QFontMetrics fm(small);

    p.save();
    p.setClipRect(QRect(left, 0, width - left, kHeaderHeight));
    p.setPen(muted);
    for (qint64 t = (viewStart / step) * step; t <= viewEnd; t += step) {
        const double x = timeToX(t);
        p.drawLine(QPointF(x, 14), QPointF(x, 19));
        p.drawText(QPointF(x + 3, 12), tickLabel(t, step));
    }
    // Milestone labels on two staggered lines; adbd is placed first — it is the
    // line that matters most — and a label that fits on neither line is left
    // to the tooltip. Labels stay inside the plot.
    QVector<const Milestone *> order;
    for (const Milestone &m : m_milestones)
        order.append(&m);
    std::stable_sort(order.begin(), order.end(), [](const Milestone *a, const Milestone *b) {
        return (a->name == QLatin1String("adbd")) > (b->name == QLatin1String("adbd"));
    });
    QVector<QPair<double, double>> taken[2];
    const int lineY[2] = {33, 49};
    for (const Milestone *m : std::as_const(order)) {
        const double w = fm.horizontalAdvance(m->name);
        const double x = std::clamp(timeToX(m->ms) - w / 2, double(left) + 2,
                                    std::max(double(left) + 2, width - w - 4));
        if (timeToX(m->ms) < left - 1 || timeToX(m->ms) > width)
            continue;
        const bool adbd = m->name == QLatin1String("adbd");
        for (int line = 0; line < 2; ++line) {
            const bool overlaps = std::any_of(taken[line].cbegin(), taken[line].cend(),
                [x, w](const QPair<double, double> &span) {
                    return x < span.second + 6 && x + w > span.first - 6;
                });
            if (overlaps)
                continue;
            p.setPen(adbd ? accent : text);
            p.drawText(QPointF(x, lineY[line]), m->name);
            taken[line].append({x, x + w});
            break;
        }
    }
    p.restore();

    // ── Frozen name column ──────────────────────────────────────────────────
    p.fillRect(QRect(0, kHeaderHeight, left, height - kHeaderHeight), panel);
    p.fillRect(QRect(0, 0, left, kHeaderHeight), panel);
    p.setPen(QPen(border, 1));
    p.drawLine(left - 1, 0, left - 1, height);
    p.setPen(muted);
    p.drawText(QRect(10, 0, left - 20, kHeaderHeight), Qt::AlignLeft | Qt::AlignVCenter,
               tr("Process  ·  time since boot →"));

    p.setFont(font());
    const QFontMetrics nameMetrics(font());
    p.save();
    p.setClipRect(QRect(0, kHeaderHeight, left, height - kHeaderHeight));
    for (int i = firstRow; i <= lastRow; ++i) {
        const Row &row = m_rows.at(i);
        const int y = kHeaderHeight + i * kRowHeight - scrollY;
        const bool isSelected = row.key == m_selectedKey;
        if (isSelected)
            p.fillRect(QRect(0, y, left - 1, kRowHeight), selected);
        else if (i % 2)
            p.fillRect(QRect(0, y, left - 1, kRowHeight), withAlpha(background, 120));

        QColor nameColor = row.severity == 2 ? danger : row.severity == 1 ? warning
                         : (row.notRunning || row.kind == RowKind::Kernel) ? muted : text;
        if (isSelected && row.severity == 0)
            nameColor = selectedText;
        p.setPen(nameColor);
        const QRect nameRect(10, y, left - kPidWidth - 18, kRowHeight);
        p.drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter,
                   nameMetrics.elidedText(row.name, Qt::ElideMiddle, nameRect.width()));
        p.setPen(muted);
        const QString pid = row.pid > 0 ? (row.notRunning ? QStringLiteral("(%1)").arg(row.pid)
                                                          : QString::number(row.pid))
                                        : QString();
        p.drawText(QRect(left - kPidWidth - 8, y, kPidWidth, kRowHeight),
                   Qt::AlignRight | Qt::AlignVCenter, pid);
    }
    p.restore();
}
