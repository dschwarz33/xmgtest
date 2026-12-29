#pragma once
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTimer>
#include <chrono>
#include <functional>
#include <utility>

namespace ktc::detail {
// The editor buffer has no authority to alter either profile collection.
// Hash the complete source in its current order, without duplicating the
// full collection or system configuration in the desktop settings.
inline QString basisId(const QJsonArray &source) {
    return QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(source).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256).toHex());
}

class EditorMemo final {
public:
    explicit EditorMemo(const QString &key):key_(key) {
        timer_.setInterval(debounce);
        timer_.setSingleShot(true);
        QObject::connect(&timer_,&QTimer::timeout,&timer_,[this]{flush();});
    }
    void bind(std::function<QJsonObject()> snapshot,std::function<void()> warn) {
        snapshot_=std::move(snapshot);
        warn_=std::move(warn);
    }
    void changed() {
        if (!snapshot_) return;
        pending_=true;
        timer_.start();
    }
    [[nodiscard]] QJsonObject read() const {
        auto store=settings();
        store.setFallbacksEnabled(false);
        const auto data=store.value(key_).toByteArray();
        if (store.status()!=QSettings::NoError || data.size()>maxBytes) return {};
        return QJsonDocument::fromJson(data).object();
    }
    void flush() {
        if (!pending_) return;
        timer_.stop();
        pending_=false;
        const auto data=QJsonDocument(snapshot_()).toJson(QJsonDocument::Compact);
        if (data.size()>maxBytes || !write(data)) warn_();
    }
    void reset() {
        timer_.stop();
        pending_=false;
        if (snapshot_ && !write({})) warn_();
    }
private:
    // One bounded, versioned form per editor. Preserve in-progress input,
    // including incomplete names, without saving on every keystroke.
    static constexpr auto debounce=std::chrono::milliseconds(500);
    static constexpr qsizetype maxBytes=4096;
    static QSettings settings() {
        return QSettings(QSettings::IniFormat,QSettings::UserScope,"KeyTempControl","desktop");
    }
    bool write(const QByteArray &data) const {
        auto store=settings();
        store.setFallbacksEnabled(false);
        if (store.value(key_).toByteArray()!=data) {
            if (data.isEmpty()) store.remove(key_);
            else store.setValue(key_,data);
            store.sync();
        }
        return store.status()==QSettings::NoError && store.value(key_).toByteArray()==data;
    }
    const QString key_;
    QTimer timer_;
    bool pending_=false;
    std::function<QJsonObject()> snapshot_;
    std::function<void()> warn_;
};
}
