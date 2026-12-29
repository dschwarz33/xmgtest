#pragma once
#include "sampleclock.hpp"
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <optional>

namespace ktc::home {
namespace limits {
// Refresh process counters every two seconds, only on the two visible data pages.
inline constexpr auto processPeriod=std::chrono::milliseconds{2000};
// A missed period plus scheduling tolerance invalidates the process baseline.
inline constexpr auto processLifetime=processPeriod*2+std::chrono::milliseconds{500};
// Shared grace period for observing the exit of a whole selection after SIGTERM.
inline constexpr auto exitGrace=std::chrono::milliseconds{1500};
// The drive layout changes slowly. Manual refresh can request an earlier read.
inline constexpr auto diskPeriod=std::chrono::seconds{15};
// Discard the disk overview if its scheduled refresh did not arrive.
inline constexpr auto diskLifetime=diskPeriod+std::chrono::seconds{3};
// Coalesce a burst of UDisks changes for a disk and its partitions.
inline constexpr auto hotplugDelay=std::chrono::milliseconds{350};
// Duration of the result message in the USB card.
inline constexpr auto usbNoticeTime=std::chrono::seconds{8};
// Bound one read-only inventory in the worker, including startup.
inline constexpr auto inventoryTimeout=std::chrono::milliseconds{1500};
// Maximum size in bytes of an lsblk response before parsing it as JSON.
inline constexpr int inventoryBytes=1024*1024;
// Stop inspecting descriptors after this many entries per collection.
inline constexpr int descriptorLimit=32768;
// Bound CPU and filesystem work even with thousands of short-lived tasks.
inline constexpr auto scanBudget=std::chrono::milliseconds{350};
// Slot limit for transient TCP socket counters, never store addresses.
inline constexpr int socketLimit=8192;
// Linux stat field positions relative to state, following the closing parenthesis.
inline constexpr int userIndex=11,kernelIndex=12,birthIndex=19,rssIndex=21;
// POSIX clock ticks are converted to shares of the machine's online CPUs.
inline constexpr double percent=100.;
// Binary conversion used for resident bytes, MiB and GiB.
inline constexpr double binary=1024.;
// SI conversion used for disk capacities and transfer rates.
inline constexpr double decimal=1000.;
// Visible rows in the Home summary. The full view shares the same snapshot.
inline constexpr int topRows=5;
// Width of a Home trend in milliseconds, including the current observation.
inline constexpr int trendMs=30'000;
}
struct TcpCounter {
    quint64 cookie=0,received=0,acked=0;
};
struct Counters {
    QString name;
    quint64 birth=0,ticks=0;
    double resident=0;
    std::optional<quint64> reads,writes;
    QHash<unsigned,TcpCounter> connections;
    bool tcpKnown=false;
};
struct Snapshot {
    sample_clock::Stamp stamp;
    long clockHz=0,cpus=0;
    QHash<int,Counters> tasks;
    bool partial=false;
};
struct Row {
    int pid;
    QString name;
    double resident;
    std::optional<double> cpu,download,upload,read,write;
    int members=1;
    // Both samples had readable descriptors but no TCP sockets. A group
    // can still report bytes from another member that owns a connection.
    bool noTcp=false;
    quint64 birth=0;
};
struct Target {
    int pid;
    quint64 birth;
    QString name;
    bool operator==(const Target &) const=default;
};
struct StopResult {
    int exited=0,pending=0,changed=0,failed=0;
};
[[nodiscard]] bool mayStop(const Target &target);
// Only signal the confirmed identities. Never fall back to a numeric kill.
[[nodiscard]] StopResult stopTasks(const QList<Target> &targets);
// A device name can be reused as soon as a stick is unplugged. DISK-SEQ
// identifies this attachment of its parent disk, even for cloned volumes.
struct UsbIdentity {
    QString disk,uuid,filesystem;
    qint64 sequence;
    bool operator==(const UsbIdentity &) const=default;
};
struct Volume {
    QString label,device,mount;
    qint64 size=-1,used=-1;
    bool usb=false;
    std::optional<UsbIdentity> target={};
    bool operator==(const Volume &) const=default;
};
struct Inventory {
    int drives=0,usbDrives=0;
    QList<Volume> volumes;
    bool valid=false;
};
[[nodiscard]] std::optional<Counters> parseTask(const QByteArray &stat,const QByteArray &io,long pageBytes);
[[nodiscard]] Snapshot collect();
[[nodiscard]] QList<Row> rows(const Snapshot &previous,const Snapshot &current);
[[nodiscard]] Inventory parseInventory(const QByteArray &json);
[[nodiscard]] Inventory inventory();
[[nodiscard]] QJsonObject liveNetwork(const QJsonObject &row,int &remainingMs);
}
