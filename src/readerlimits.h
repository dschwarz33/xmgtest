#pragma once

#include "curve.hpp"
#include <chrono>
#include <cstddef>
#include <unistd.h>

namespace ktc::detail {
// Preserve the existing protocol IDs. Frames use a separate endpoint.
// Package requests read only the powercap counters for CLI fan control.
enum class ReadGroup : quint32 { Board=1, Gpu, Peripheral, Frames, Package };
// Private command-line argument for a read-only sensor child.
inline constexpr char sensorWorkerArg[]="--ktc-sensor-worker";

namespace reader {
// Bit assignments in the local sensor request. Never reuse a flag for a second purpose.
enum Flags : quint32 { Rpm=1, Check=2, Capabilities=4, Rescan=8 };
// Reject unknown flags before the worker starts any device access.
inline constexpr quint32 mask=Rpm|Check|Capabilities|Rescan;
// The spawn actions map the private SOCK_SEQPACKET endpoint to stdin.
inline constexpr int channel=STDIN_FILENO;
// Only stdin, stdout and stderr may be inherited by a reader.
inline constexpr int childFirstPrivateFd=STDERR_FILENO+1;
// Retain the existing sensor protocol's maximum payload size in bytes.
inline constexpr std::size_t sensorPacketBytes=64*1024;
// The smaller Present reply contains only a status and numeric frame fields.
inline constexpr std::size_t framePacketBytes=1024;
// The board's first passive sample may wait for worker startup and an EC check.
inline constexpr std::chrono::milliseconds primeBudget{450};
// Never wait for or accept a sensor reply older than the controller's freshness limit.
inline constexpr std::chrono::microseconds sensorTimeout=std::chrono::milliseconds{curve::maxAgeMs};
// Back off failed sensor connections to avoid repeated process creation.
inline constexpr std::chrono::microseconds sensorRetry=std::chrono::seconds{2};
// The first frame request includes process startup and the X11 handshake.
inline constexpr std::chrono::milliseconds initialFrameBudget{75};
// Subsequent frame requests reuse the connection and have a shorter deadline.
inline constexpr std::chrono::milliseconds frameBudget{20};
// Leave an unavailable X server alone between connection attempts.
inline constexpr std::chrono::milliseconds frameRetry=std::chrono::seconds{5};
// Retain the sensor reader's short teardown grace period for both worker types.
inline constexpr std::chrono::milliseconds closeBudget{12};
// Space nonblocking exit checks within the caller's remaining deadline.
inline constexpr std::chrono::milliseconds exitCheck{1};
// Check delayed exits out of band, at most 20 times per second while pending.
inline constexpr std::chrono::milliseconds reapInterval{50};
// Reserve room for two independent samplers, each with board, GPU, peripheral and FPS readers.
inline constexpr std::size_t workerCapacity=2*4;
}
}
