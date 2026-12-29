#pragma once
#include <chrono>
#include <QtGlobal>
namespace ktc::console::limits {
// One D-Bus turn projects at most this many rows to keep the owner event loop available.
inline constexpr qsizetype pageRows=16;
// Maximum UTF-8 bytes for one compact response, including bounded event descriptions.
inline constexpr qsizetype pageBytes=128*1024;
// Do not assemble unbounded data from an untrusted or defective peer.
inline constexpr qsizetype historyBytes=12*1024*1024;
// Total boot time per read, including lookup, handshake, suspension and all pages.
inline constexpr std::chrono::milliseconds historyTimeout=std::chrono::seconds{10};
// Match the existing trace's maximum interval between two consecutive observations.
inline constexpr std::chrono::microseconds gap=std::chrono::seconds{2};
}
