#ifndef PROCESSTIMELINEVIEW_H
#define PROCESSTIMELINEVIEW_H

#include <QAbstractScrollArea>
#include <QString>
#include <QVector>

/**
 * The Processes tab's timeline: one row per process in the order they
 * started, a bar from its start to now, on a time-since-boot axis.
 *
 * Read top to bottom it is the boot sequence. Vertical lines mark when init
 * first started key services (logd, zygote, surfaceflinger, adbd, ...); the
 * span before adbd is shaded — those processes started before adb could
 * connect, and their times come from /proc, not from a live capture.
 *
 * A service restarted since its first start shows a dashed lead from that
 * first start to the running instance; crashes, ANRs, restarts and exits
 * from the logs are marked on the row.
 *
 * Ctrl+wheel zooms around the pointer, Shift+wheel pans; fitBoot() frames
 * the boot, fitAll() the whole uptime. Clicking a row reports its key.
 */
class ProcessTimelineView : public QAbstractScrollArea
{
    Q_OBJECT

public:
    enum class RowKind : quint8 { Service, App, Other, Kernel };
    enum class MarkKind : quint8 { Start, Restart, Crash, Anr, Exit };

    struct Mark {
        qint64   ms   = -1;
        MarkKind kind = MarkKind::Start;
    };

    struct Row {
        QString key;
        QString name;
        QString tooltip;
        int     pid = 0;
        RowKind kind = RowKind::Other;
        qint64  startMs      = -1;   ///< the running instance; -1 when not running
        qint64  firstStartMs = -1;   ///< init's first start of the service, if earlier
        bool    notRunning   = false;
        int     severity     = 0;    ///< 0 fine, 1 restarted, 2 crashed / failed
        QVector<Mark> marks;
    };

    struct Milestone {
        qint64  ms = -1;
        QString name;
    };

    explicit ProcessTimelineView(QWidget *parent = nullptr);

    /** Rows in display order; @p nowMs is the device's uptime, the right end. */
    void setData(QVector<Row> rows, QVector<Milestone> milestones, qint64 nowMs);
    /** Highlight the row with @p key and scroll it into view. */
    void setSelectedKey(const QString &key);

    /** Frame the boot: from 0 to just after the last early start. */
    void fitBoot();
    /** Frame everything from boot to now. */
    void fitAll();

signals:
    void rowActivated(const QString &key);
    /** Right-click on a row (already activated) at @p globalPos. */
    void rowContextMenuRequested(const QString &key, const QPoint &globalPos);

protected:
    void contextMenuEvent(QContextMenuEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    bool viewportEvent(QEvent *event) override;
    void scrollContentsBy(int dx, int dy) override;

private:
    enum class Fit : quint8 { None, Boot, All };

    int    plotLeft() const;
    int    plotWidth() const;
    double timeToX(qint64 ms) const;
    qint64 xToTime(double x) const;
    int    rowAt(int y) const;
    qint64 bootEndMs() const;
    void   applyFit();
    void   setScale(double msPerPixel, qint64 anchorMs, double anchorX);
    void   updateScrollBars();

    QVector<Row>       m_rows;
    QVector<Milestone> m_milestones;
    qint64  m_nowMs      = 0;
    double  m_msPerPixel = 50.0;
    Fit     m_fit        = Fit::Boot;
    QString m_selectedKey;
};

#endif // PROCESSTIMELINEVIEW_H
