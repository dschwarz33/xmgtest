#pragma once
#include "records.hpp"
#include <QWidget>
#include <memory>

namespace ktc {
class Timeline final : public QWidget {
    struct State;
public:
    // Plain data only. Build off-thread, then transfer exclusive ownership.
    class Prepared final {
        friend class Timeline;
        std::unique_ptr<State> data_;
    public:
        Prepared();
        ~Prepared();
        Prepared(Prepared &&) noexcept;
        void append(const QJsonObject &sample);
    };
    void display(Prepared &&prepared);
    explicit Timeline(QWidget *parent=nullptr);
    ~Timeline() override;
    void setData(const Samples &rows);
    void push(const QJsonObject &sample);
    void clear();
    void mark(qint64 us);

protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;

private:
    std::unique_ptr<State> state_;
};
}
