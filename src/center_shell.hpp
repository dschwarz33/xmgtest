#pragma once
#include <QWidget>
#include <array>
class QJsonObject;
class QLabel;
class QHBoxLayout;
class QPushButton;
class QStackedWidget;
class QTabBar;
namespace ktc::center {
enum class Group { Dashboard, Gamer, Diagnostics, Benchmark, Oasis, Settings, Count };
[[nodiscard]] QString styleSheet();
class Shell final:public QWidget {
    Q_OBJECT
public:
    Shell();
    void add(Group group,const QString &key,const QString &title,QWidget *page);
    bool go(const QString &key);
    [[nodiscard]] QString current() const;
    void addAction(QWidget *action);
    void setHost(const QJsonObject &host);
    void live(const QString &mode,const QString &time);
    void message(const QString &message);
signals:
    void changed();
private:
    struct Category {
        QPushButton *button=nullptr;
        QTabBar *tabs=nullptr;
        QString name;
    };
    void resizeEvent(QResizeEvent *) override;
    void select(int group);
    std::array<Category,int(Group::Count)> groups_;
    QStackedWidget *pages_,*bars_;
    QWidget *side_,*device_;
    std::array<QLabel*,3> hardware_;
    QLabel *logo_,*title_,*live_,*state_,*version_;
    QHBoxLayout *actions_;
    bool compact_=false;
};
}
