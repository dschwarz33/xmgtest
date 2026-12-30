#pragma once
#include "net_feed.hpp"
#include <QWidget>
#include <array>

class QLabel;
class QPushButton;
namespace ktc::home {class Spark;}

namespace ktc::gaming {
// GUI-only view. Rendering cannot trigger a new probe, scan or profile change.
class NetworkStrip final:public QWidget {
public:
    NetworkStrip();
    void present(const netdiag::LocalLink &link,qint64 replyMs,double latencyMs,const QString &hint);
    void clear();
    QPushButton *diagnostics;
private:
    struct Tile {
        QLabel *value=nullptr,*detail=nullptr;
        home::Spark *trend=nullptr;
        qint64 lastMs=-1;
        void clear();
        void sample(qint64 stamp,double value,bool latency,const QString &empty);
    };
    QLabel *type_,*radio_,*symbol_;
    quint64 epoch_=0;
    std::array<Tile,2> traffic_;
    Tile router_;
};
}
