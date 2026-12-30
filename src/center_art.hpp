#pragma once
#include <QIcon>
#include <QWidget>
#include <functional>
class QLabel;
namespace ktc::center {
enum class Icon { Dashboard, Game, Pulse, Gauge, Water, Settings, Cpu, Gpu, Memory, Network, Drive,
                  Usb, Mount, Eject, Arrow, Refresh, App, Programs, Search, Download, Upload, Laptop,
                  Power, Fan, Record, Folder, Chart };
[[nodiscard]] QIcon icon(Icon shape,const QColor &color);
QLabel *symbol(Icon shape,const QColor &color,int size=20);
QLabel *label(const QString &text,const char *role="plain");
// The banner only opens the profile overview. It cannot grant permissions.
class Banner final:public QWidget {
    QLabel *badge_,*detail_;
    QPixmap controller_;
public:
    explicit Banner(QWidget *parent=nullptr);
    void status(const QString &status,const QString &detail,bool active);
    std::function<void()> open;
protected:
    void paintEvent(QPaintEvent *) override;
};
}
