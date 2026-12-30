#pragma once
#include <QJsonObject>
#include <QWidget>
#include <array>

class QLabel;
namespace ktc {
namespace home {class Spark;}

// The monitor supplies one row per tick. Painting, navigation and expiry
// refresh only the displayed values and never append a second sample.
class PowerStrip final:public QWidget {
public:
    PowerStrip();
    void append(const QJsonObject &row);
    void present(const QJsonObject &live);
private:
    enum Channel { Cpu,Gpu,Combined,Count };
    struct Tile {
        QLabel *watts=nullptr,*peak=nullptr;
        home::Spark *trend=nullptr;
    };
    std::array<Tile,Count> tiles_{};
    static std::array<QJsonValue,Count> readings(const QJsonObject &row);
};
}
