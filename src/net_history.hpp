#pragma once
#include <QJsonObject>
#include <QList>
#include <deque>

namespace ktc::netdiag {
// Keep a single compact copy per sample. Limit the replay budget independently
// of optional fields in an external recording. Only the GUI owns the cursor.
class History final {
public:
    void remember(const QJsonObject &sample);
    [[nodiscard]] QList<QJsonObject> range(int cursor) const;
    [[nodiscard]] int size() const { return int(rows.size()); }
    [[nodiscard]] bool truncated() const { return clipped; }
private:
    std::deque<QByteArray> rows;
    qsizetype bytes=0;
    bool clipped=false;
};
[[nodiscard]] QJsonObject displaySample(const QJsonObject &sample);
}
