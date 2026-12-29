#pragma once
#include <QString>
#include <atomic>

namespace ui {
// Set once before constructing widgets. Translated UI never changes protocol keys.
inline std::atomic<bool> english{false};
inline QString tr(const char *de,const char *en) {
    return QString::fromUtf8(english.load(std::memory_order_relaxed) ? en : de);
}
}
