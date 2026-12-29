#include "oasis_preferences.hpp"
#include "oasis_protocol.hpp"
#include "oasis_store.hpp"
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <algorithm>

namespace ktc::oasis_panel {
namespace {
QSettings settings() {
    return QSettings(QSettings::IniFormat,QSettings::UserScope,"KeyTempControl","desktop");
}
bool correctTarget(const QString &target) {
    return target.startsWith(savedSelector) && lct::validId(target.sliced(savedSelector.size()));
}
bool valid(const Draft &d) {
    static const QRegularExpression color(QStringLiteral(R"(\A#[0-9A-Fa-f]{6}\z)"));
    return d.fan>=lct::minFan && d.fan<=lct::maxDuty && d.pump>=lct::minPump &&
        d.pump<=lct::maxDuty && color.match(d.rgb).hasMatch() &&
        (d.effect=="off" || d.effect=="static" || d.effect=="breathe" ||
         d.effect=="breathe-color" || d.effect=="colorful");
}
}
std::optional<Draft> loadDraft() {
    auto store=settings();
    store.setFallbacksEnabled(false);
    const auto bytes=store.value(draftKey).toByteArray();
    if (store.status()!=QSettings::NoError || bytes.isEmpty() || bytes.size()>maxDraftBytes) return {};
    const auto data=QJsonDocument::fromJson(bytes).object();
    const Draft out{data["fan"].toInt(),data["pump"].toInt(),data["mode"].toString(),data["rgb"].toString()};
    if (!valid(out)) return {};
    return out;
}
bool saveDraft(const Draft &draft) {
    if (!valid(draft)) return false;
    auto store=settings();
    store.setFallbacksEnabled(false);
    if (store.status()!=QSettings::NoError) return false;
    const QJsonObject data{{"fan",draft.fan},{"pump",draft.pump},{"mode",draft.effect},{"rgb",draft.rgb}};
    store.setValue(draftKey,QJsonDocument(data).toJson(QJsonDocument::Compact));
    store.sync();
    return store.status()==QSettings::NoError && loadDraft()==draft;
}
bool approved(const QString &target) {
    auto store=settings();
    store.setFallbacksEnabled(false);
    return correctTarget(target) && store.value(linkKey).toString()==target &&
           store.status()==QSettings::NoError;
}
bool approve(const QString &target,bool enable) {
    if (!correctTarget(target)) return false;
    auto store=settings();
    store.setFallbacksEnabled(false);
    if (enable) store.setValue(linkKey,target);
    else if (store.value(linkKey).toString()==target) store.remove(linkKey);
    store.sync();
    return store.status()==QSettings::NoError && approved(target)==enable;
}
void Retry::reset() { *this={}; }
void Retry::failed(qint64 bootMs) {
    failures_=std::min(failures_+1,retryPeriods.size());
    failedAt_=bootMs;
}
qint64 Retry::delaySeconds() const {
    return failures_?retryPeriods[failures_-1].count():0;
}
bool Retry::due(qint64 bootMs) const {
    if (bootMs<0) return false;
    return !failures_ || (failedAt_>=0 && bootMs>=failedAt_ &&
        std::chrono::milliseconds(bootMs-failedAt_)>=retryPeriods[failures_-1]);
}
}
