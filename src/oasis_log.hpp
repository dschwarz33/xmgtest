#pragma once

#include <QWidget>
#include <memory>

namespace ktc {
// The GUI owns each log. Only sanitized, bounded lines leave the GUI thread.
class OasisLog final : public QWidget {
    Q_OBJECT
public:
    enum class Level { Info, Warning, Error };
    explicit OasisLog(QWidget *parent=nullptr);
    ~OasisLog() override;

    // Pass application-generated summaries, never BlueZ data or command arguments.
    void append(Level level,const QString &message);
private:
    struct State;
    std::unique_ptr<State> d;
};
}
