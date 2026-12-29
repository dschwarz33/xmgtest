#pragma once
#include <QStringList>
#include <QMap>
namespace ktc::tuned {
// Keep configuration and draft files below this byte limit.
inline constexpr qint64 maxBytes=64*1024;
// Profile identifiers allow at most this many ASCII characters.
inline constexpr int maxName=48;
// Longest supported literal inheritance chain including the selected base.
inline constexpr int maxDepth=8;
using Options=QMap<QString,QString>;
struct Snapshot {
    Options ac,battery,defaults;
    QString active,comparison;
    QMap<QString,Options> effective;
    QMap<QString,QStringList> lineage;
};
[[nodiscard]] bool identifier(const QString &name);
[[nodiscard]] QByteArray readFile(const QString &path,bool local=false);
[[nodiscard]] Snapshot inspect(const QString &root={});
}
