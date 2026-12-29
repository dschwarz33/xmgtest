#pragma once
#include <QJsonObject>
#include <QJsonArray>

namespace ktc::netdiag {
// Restrict the public schema to anonymous values, even for imported captures.
[[nodiscard]] QJsonObject anonymize(const QJsonObject &network);
[[nodiscard]] QJsonObject exportRow(const QJsonObject &sample);
[[nodiscard]] bool normalizeReplay(QJsonObject &sample);
[[nodiscard]] QString assessment(const QJsonObject &row,const QJsonObject &network);
void addEvents(QJsonObject &row,const QJsonObject &network);
void addColumns(QJsonObject &csv);
}
