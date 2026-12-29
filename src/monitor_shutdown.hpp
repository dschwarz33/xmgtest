#pragma once

#include "fanlimits.h"
#include "records.hpp"
#include <QCoreApplication>
#include <QEventLoop>
#include <QThread>
#include <QTimer>
#include <functional>
#include <utility>

namespace ktc::detail {
// The window owns both objects and may close only after joined(). All state
// changes here happen on the GUI thread, including delivery of finished().
class MonitorShutdown final : public QObject {
    QThread &worker;
    bool closing=false,done=false,draining=false;
    std::function<void()> completion;

    void checkCompletion() {
        if (!closing || done) return;
        // finished() can precede destruction of thread-local resources.
        // Never wait for them on the GUI thread.
        if (!worker.wait(0)) {
            QTimer::singleShot(defaultIntervalMs,this,&MonitorShutdown::checkCompletion);
            return;
        }
        done=true;
        const auto callback=std::move(completion);
        callback();
    }
public:
    explicit MonitorShutdown(QThread &thread):worker(thread) {}
    [[nodiscard]] bool started() const { return closing; }
    [[nodiscard]] bool joined() const { return done; }
    void begin(std::function<void()> stalled,std::function<void()> completed) {
        if (closing) return;
        closing=true;
        completion=std::move(completed);
        connect(&worker,&QThread::finished,this,&MonitorShutdown::checkCompletion,Qt::QueuedConnection);
        worker.requestInterruption();
        // Also cover an already-finished worker and failure to launch.
        if (!worker.isRunning()) QTimer::singleShot(0,this,&MonitorShutdown::checkCompletion);
        QTimer::singleShot(fan_limits::startWindow,Qt::PreciseTimer,this,[this,notify=std::move(stalled)] {
            if (!done) notify();
        });
    }
    // Only for a forced application exit that bypassed window close. A second
    // exit() can unwind a nested QEventLoop before the worker has left the
    // driver. Keep dispatching GUI events, sleeping between them, until joined.
    void drainOnExit() {
        if (!closing || done || draining) return;
        draining=true;
        while (!done) QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);
    }
};
}
