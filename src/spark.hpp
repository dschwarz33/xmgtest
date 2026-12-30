#pragma once
#include "home_data.hpp"
#include "language.hpp"
#include "telemetry.hpp"
#include <QPainter>
#include <QPainterPath>
#include <QWidget>
#include <algorithm>
#include <deque>
#include <limits>

namespace ktc::home {
// Draw a bounded 30-second line with its own local scale. Missing, stale
// and cross-suspend points are never interpolated.
class Spark final:public QWidget {
    struct Point {qint64 ms;QJsonValue value;};
    std::deque<Point> points_;
    QColor color_;
    double span_;
    int segment_=-1;
public:
    Spark(QColor color,double span):color_(color),span_(span) {
        setFixedHeight(39);
        setToolTip(ui::tr("Verlauf über 30 Sekunden mit eigener Skala","Last 30 seconds, independent scale"));
    }
    [[nodiscard]] QJsonValue peak() const {
        QJsonValue high;
        for (const auto &point:points_) if (point.value.isDouble() &&
            (!high.isDouble() || point.value.toDouble()>high.toDouble())) high=point.value;
        return high;
    }
    void clear() {
        if (points_.empty()) return;
        points_.clear();
        update();
    }
    void append(qint64 ms,int segment,QJsonValue value) {
        if (ms<0) {clear();return;}
        if (segment!=segment_ || (!points_.empty() && points_.back().ms>=ms)) points_.clear();
        segment_=segment;
        points_.push_back({ms,value});
        while (points_.size()>size_t(limits::trendMs/defaultIntervalMs+1) || ms-points_.front().ms>limits::trendMs)
            points_.pop_front();
        update();
    }
private:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(QColor("#2b333e"),1,Qt::DashLine));
        p.drawLine(0,height()/2,width(),height()/2);
        double lo=std::numeric_limits<double>::max(),hi=std::numeric_limits<double>::lowest();
        for (const auto &point:points_) if (point.value.isDouble()) {
            lo=std::min(lo,point.value.toDouble());hi=std::max(hi,point.value.toDouble());
        }
        if (hi<lo) return;
        const double range=std::max(span_,hi-lo);
        QLinearGradient fill(0,0,0,height());
        fill.setColorAt(0,QColor(color_.red(),color_.green(),color_.blue(),74));
        fill.setColorAt(1,QColor(color_.red(),color_.green(),color_.blue(),0));
        QPainterPath path;
        double startX=0;
        const auto flush=[&] {
            if (path.elementCount()>1) {
                QPainterPath area=path;
                area.lineTo(path.currentPosition().x(),height());area.lineTo(startX,height());area.closeSubpath();
                p.fillPath(area,fill);
                p.strokePath(path,QPen(color_,1.9,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            }
            path=QPainterPath();
        };
        qint64 last=0;
        for (const auto &point:points_) {
            if (!point.value.isDouble() || point.ms-last>curve::maxAgeMs) flush();
            if (!point.value.isDouble()) continue;
            const auto x=3+(width()-7)*(1.-double(points_.back().ms-point.ms)/limits::trendMs);
            const auto y=height()*.5-(point.value.toDouble()-(hi+lo)/2)*(height()-9)/range;
            if (path.elementCount()==0) {startX=x;path.moveTo(x,y);}
            else path.lineTo(x,y);
            last=point.ms;
        }
        if (path.elementCount()) {
            p.setPen(Qt::NoPen);p.setBrush(color_);
            p.drawEllipse(path.currentPosition(),2.8,2.8);
        }
        flush();
    }
};
}
