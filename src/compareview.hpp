#pragma once
#include <QDialog>
#include <memory>
namespace ktc {
class CompareView final : public QDialog {
public:
    explicit CompareView(QWidget *parent=nullptr,const QString &initialPath={});
    ~CompareView() override;
protected:
    void done(int result) override;
private:
    struct State;
    std::unique_ptr<State> d;
    void load(int side,const QString &path);
    void frames(int side);
    void save(int side);
    void refresh();
    void busy(bool active,const QString &message);
};
}
