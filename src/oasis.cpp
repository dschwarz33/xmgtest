#include "oasis.hpp"
#include "oasis_limits.h"
#include "oasis_protocol.hpp"
#include "oasis_store.hpp"
#include "sampleclock.hpp"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusReply>
#include <QDeadlineTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QLockFile>
#include <QScopeGuard>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>
#include <thread>
#include <utility>

namespace ktc {
namespace {

using Interfaces = QMap<QString, QVariantMap>;
using Objects = QMap<QDBusObjectPath, Interfaces>;

constexpr auto bluez = "org.bluez";
constexpr auto adapterIface = "org.bluez.Adapter1";
constexpr auto deviceIface = "org.bluez.Device1";
constexpr auto serviceIface = "org.bluez.GattService1";
constexpr auto charIface = "org.bluez.GattCharacteristic1";
constexpr auto properties = "org.freedesktop.DBus.Properties";
constexpr auto manager = "org.freedesktop.DBus.ObjectManager";
constexpr int defaultSeconds = 5;
constexpr int verifySeconds = 3;
#ifdef KTC_OASIS_SIMULATOR
constexpr int scanTickMs = 250; // shorten synthetic radio windows on the private test bus
#else
constexpr int scanTickMs = 1000;
#endif
constexpr auto savedPrefix = "saved:";
constexpr int rememberArgs = 3, forgetArgs = 2, strictForgetArgs = 3;
constexpr int minSeconds = 1;
constexpr int maxSeconds = 30;
constexpr int argDuration = 1;
constexpr int argAction = 0, argAddress = 1, argFan = 2, argPump = 3, argMode = 4;
constexpr int scanArgs = 2, statusArgs = 2, setArgs = 5;

using lct::Error;
using lct::require;
using lct::Binding;

QJsonObject result(bool ok, const QString &message) {
    return {{"ok", ok}, {"message", message}};
}

void append(QJsonObject &out, const QJsonObject &values) {
    for (auto it = values.constBegin(); it != values.constEnd(); ++it)
        out.insert(it.key(), it.value());
}

QString pathOf(const QVariant &property) {
    return property.value<QDBusObjectPath>().path();
}

// BlueZ associates discovery filters and notifications with the client bus name.
// Using a dedicated connection releases our own sessions even on an early return.
class Transport final {
    const QString name = "keytemp-oasis-" + QUuid::createUuid().toString(QUuid::Id128);
    QString endpoint_;

public:
#ifdef KTC_OASIS_SIMULATOR
    // Test target never opens the host system bus.
    QDBusConnection bus = QDBusConnection::connectToBus(qEnvironmentVariable("KTC_TEST_ADDRESS"), name);
#else
    QDBusConnection bus = QDBusConnection::connectToBus(QDBusConnection::SystemBus, name);
#endif

    Transport() = default;
    Transport(const Transport &) = delete;
    Transport &operator=(const Transport &) = delete;

    ~Transport() { QDBusConnection::disconnectFromBus(name); }
    const QString &endpoint() const { return endpoint_; }

    QString currentOwner() const {
        require(bus.isConnected(), "Kein Zugriff auf den Systembus für BlueZ.");
        // A replacement BlueZ process cannot inherit the previous GATT session.
        auto owner = QDBusMessage::createMethodCall("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                     "org.freedesktop.DBus", "GetNameOwner");
        owner << QString::fromLatin1(bluez);
        const QDBusReply<QString> reply(bus.call(owner, QDBus::Block, int(oasis_limits::callTimeout.count())));
        require(reply.isValid() && reply.value().startsWith(':'), "BlueZ ist nicht verfügbar.");
        return reply.value();
    }

    void bind() { endpoint_ = currentOwner(); }

    QDBusMessage call(const QString &path, const QString &iface, const QString &method,
                      const QVariantList &args = {},
                      std::chrono::milliseconds timeout = oasis_limits::callTimeout) const {
        auto request = QDBusMessage::createMethodCall(endpoint_, path, iface, method);
        request.setArguments(args);
        const auto reply = bus.call(request, QDBus::Block, int(timeout.count()));
        // Qt can omit the sender on a synchronous reply. Requests always
        // address the bound unique owner. Reject a different explicit sender.
        require(reply.type() == QDBusMessage::ReplyMessage &&
                (reply.service().isEmpty() || reply.service() == endpoint_),
                QString("BlueZ %1 fehlgeschlagen (%2).").arg(method, reply.errorName()));
        return reply;
    }

    Objects objects() const {
        const static auto registerMaps = [] {
            qDBusRegisterMetaType<Interfaces>();
            return qDBusRegisterMetaType<Objects>();
        }();
        Q_UNUSED(registerMaps)
        const QDBusReply<Objects> reply(call("/", manager, "GetManagedObjects"));
        require(reply.isValid(), "Unerwartetes BlueZ-Objektformat.");
        return reply.value();
    }

    // Do not let an exception escape from a scope guard.
    void release(const QString &path, const QString &iface, const QString &method) const noexcept {
        const auto request = QDBusMessage::createMethodCall(endpoint_, path, iface, method);
        (void)bus.call(request, QDBus::Block, int(oasis_limits::callTimeout.count()));
    }

    void write(const QString &path, const QByteArray &payload) const {
        const QVariantMap options{{"type", "request"}};
        const auto reply=call(path, charIface, "WriteValue", {payload, options});
        require(reply.arguments().isEmpty(), "Unerwartete Bestätigung von BlueZ für WriteValue.");
    }
};

struct Device {
    QString path;
    QString address;
    QString name;
    QString model;
    bool connected;
    bool resolved;
    bool stateKnown;
};

QList<Device> candidates(const Objects &objects) {
    QList<Device> found;
    for (auto it = objects.cbegin(); it != objects.cend(); ++it) {
        const auto props = it.value().value(deviceIface);
        if (props.isEmpty())
            continue;
        const auto name = props.value("Name").toString();
        const auto model = lct::modelForName(name);
        const auto address = props.value("Address").toString().toUpper();
        if (!model.isEmpty() && lct::validAddress(address)) {
            const auto link = props.value("Connected");
            const auto services = props.value("ServicesResolved");
            const bool known = link.metaType().id() == QMetaType::Bool &&
                               services.metaType().id() == QMetaType::Bool;
            found.push_back({it.key().path(), address, name, model,
                             known && link.toBool(), known && services.toBool(), known});
        }
    }
    return found;
}

Device lookup(const Objects &objects, const QString &address) {
    std::optional<Device> selected;
    for (const auto &candidate : candidates(objects)) {
        if (candidate.address != address)
            continue;
        require(!selected, "Adresse ist mehreren Bluetooth-Adaptern zugeordnet. Bitte nur einen verwenden.");
        selected = candidate;
    }
    require(selected.has_value(), "Keine bekannte OASIS unter dieser Adresse. Erst einschalten und suchen.");
    require(selected->stateKnown, "Bluetooth-Verbindungszustand nicht eindeutig.");
    return *selected;
}

// A cached RSSI in GetManagedObjects never proves a current sighting.
// Watch actual discovery events on our own bus connection. The final
// snapshot supplies attributes only for paths seen during this discovery.
class Sightings final : public QObject {
    Q_OBJECT
public:
    QSet<QString> paths;

    explicit Sightings(Transport &io) {
        require(io.bus.connect(io.endpoint(), "/", manager, "InterfacesAdded", this,
                               SLOT(added(QDBusMessage))) &&
                io.bus.connect(io.endpoint(), {}, properties, "PropertiesChanged", this,
                               SLOT(updated(QString,QVariantMap,QStringList,QDBusMessage))),
                "Aktuelle Bluetooth-Sichtungen lassen sich nicht erfassen.");
    }

public slots:
    void added(const QDBusMessage &event) {
        const auto args = event.arguments();
        constexpr int pathField = 0, interfacesField = 1, fieldCount = 2;
        if (args.size() != fieldCount)
            return;
        const auto ifaces = qdbus_cast<Interfaces>(args.at(interfacesField));
        if (ifaces.contains(deviceIface))
            paths.insert(pathOf(args.at(pathField)));
    }
    void updated(const QString &iface, const QVariantMap &changed, const QStringList &,
                 const QDBusMessage &event) {
        if (iface == deviceIface && (changed.contains("RSSI") || changed.contains("AdvertisingData") ||
                                    changed.contains("ManufacturerData") || changed.contains("ServiceData")))
            paths.insert(event.path());
    }
};

struct Observation {
    Device device;
    QVariant signal;
    bool saved;
};

QList<Observation> discover(Transport &io, int duration, const std::optional<Binding> &saved) {
    const auto initial = io.objects();
    QList<QString> sessions;
    const auto stop = qScopeGuard([&] {
        for (const auto &path : std::as_const(sessions))
            io.release(path, adapterIface, "StopDiscovery");
    });
    for (auto it = initial.cbegin(); it != initial.cend(); ++it) {
        if (!it.value().value(adapterIface).value("Powered").toBool())
            continue;
        const auto path = it.key().path();
        // A name-only advertisement need not contain the UART service UUID.
        const QVariantMap filter{{"Transport", "le"}, {"DuplicateData", true}};
        io.call(path, adapterIface, "SetDiscoveryFilter", {filter});
        io.call(path, adapterIface, "StartDiscovery");
        sessions.append(path);
    }
    require(!sessions.isEmpty(), "Kein eingeschalteter Bluetooth-Adapter vorhanden.");
    Sightings live(io);
    QEventLoop loop;
    QTimer::singleShot(duration * scanTickMs, &loop, &QEventLoop::quit);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    const auto snapshot = io.objects();
    QList<Observation> observations;
    for (const auto &device : candidates(snapshot)) {
        const auto props = snapshot.value(QDBusObjectPath(device.path)).value(deviceIface);
        const bool own = saved && saved->address == device.address && saved->model == device.model;
        if (!sessions.contains(pathOf(props.value("Adapter"))) ||
            !(live.paths.contains(device.path) || (own && device.connected)))
            continue;
        observations.append({device, props.value("RSSI"), own});
    }
    return observations;
}

QString maskedLabel(const Device &d) {
    return Binding{d.address,d.model,{}}.describe().value("label").toString();
}

QJsonObject scan(Transport &io, int seconds, const std::optional<Binding> &saved, const QString &runtime) {
    QJsonArray devices;
    QJsonObject tickets;
    const auto observations = discover(io, seconds, saved);
    QMap<QString,int> counts;
    for (const auto &observation : observations)
        ++counts[maskedLabel(observation.device)];
    for (const auto &observation : observations) {
        const auto &device = observation.device;
        const Binding selection{device.address, device.model, observation.saved ? saved->id : QString{}};
        auto row = selection.describe();
        row.remove("id");
        row["connected"] = device.connected;
        row["rssi_dbm"] = observation.signal.isValid() ? QJsonValue(observation.signal.toInt()) : QJsonValue::Null;
        // A truncated label must allow an unambiguous human selection.
        const bool ambiguous = counts.value(maskedLabel(device)) != 1;
        row["ambiguous"] = ambiguous;
        if (!saved && !ambiguous) {
            const auto token = lct::newId();
            tickets[token] = lct::digest(token, device.address, device.model);
            row["token"] = token;
        }
        devices.append(row);
    }
    lct::replaceTickets(runtime, tickets);
    auto out = result(true, devices.isEmpty() ? "Keine OASIS live erkannt." :
                      "Nur die eigene OASIS auswählen und vor dem Speichern eindeutig zuordnen.");
    out["devices"] = devices;
    out["selection_seconds"] = lct::selectionSeconds;
    return out;
}

Device selectLive(Transport &io, const std::optional<Binding> &own,
                  const QString &token = {}, const QString &digest = {}) {
    // A saved connected unit need not be broadcasting. Never use a cached
    // disconnected device as proof of a current advertisement.
    if (own) {
        for (const auto &d : candidates(io.objects())) {
            if (d.address == own->address && d.model == own->model && d.connected)
                return d;
        }
    }
    std::optional<Device> target;
    const auto observations = discover(io, verifySeconds, own);
    for (const auto &entry : observations) {
        const auto &d = entry.device;
        const bool match = own ? entry.saved : lct::digest(token,d.address,d.model) == digest;
        if (!match)
            continue;
        require(!target, "Gerätezuordnung ist mehrdeutig. Bitte nur einen Bluetooth-Adapter verwenden.");
        target = d;
    }
    require(target.has_value(), "Die ausgewählte OASIS ist aktuell nicht eindeutig sichtbar.");
    if (!own) {
        for (const auto &entry : observations) {
            require(entry.device.address == target->address || maskedLabel(entry.device) != maskedLabel(*target),
                    "Mehrere Geräte mit derselben Kurzkennung. Auswahl nicht eindeutig.");
        }
    }
    return *target;
}

struct Channels { QString tx, rx; };

Channels channels(const Objects &objects, const QString &devicePath) {
    QString service;
    Channels selected;
    for (auto it = objects.cbegin(); it != objects.cend(); ++it) {
        const auto node = it.value().value(serviceIface);
        if (pathOf(node.value("Device")) != devicePath || node.value("UUID").toString().toLower() != lct::service)
            continue;
        require(service.isEmpty(), "Mehrere UART-Dienste, Zuordnung unklar.");
        service = it.key().path();
    }
    require(!service.isEmpty(), "Der erwartete UART-Dienst fehlt.");
    for (auto it = objects.cbegin(); it != objects.cend(); ++it) {
        const auto node = it.value().value(charIface);
        if (pathOf(node.value("Service")) != service)
            continue;
        const auto id = node.value("UUID").toString().toLower();
        const auto flags = node.value("Flags").toStringList();
        if (id == lct::tx) {
            require(selected.tx.isEmpty() && flags.contains("write"), "Kein eindeutiger bestätigter Schreibkanal.");
            selected.tx = it.key().path();
        }
        if (id == lct::rx) {
            require(selected.rx.isEmpty() && flags.contains("notify"), "Kein eindeutiger Antwortkanal.");
            require(!node.value("Notifying").toBool(), "Ein anderer Client überwacht diese OASIS bereits.");
            selected.rx = it.key().path();
        }
    }
    require(!selected.rx.isEmpty() && !selected.tx.isEmpty(), "Unvollständige OASIS-Charakteristiken.");
    return selected;
}

// Only consume a fresh notification on the selected characteristic. Old BlueZ
// Value entries can survive reconnection and do not constitute a handshake.
class Inbox final : public QObject {
    Q_OBJECT
    QString model_;
    QEventLoop loop_;
    enum class Phase { Idle, Firmware, Meter } phase_ = Phase::Idle;
    qint64 startedMs_ = -1;
    qint64 budgetMs_ = 0;
    std::optional<int> flow;

    [[nodiscard]] qint64 remainingMs() const {
        const auto now = sample_clock::bootMs();
        return startedMs_ >= 0 && now >= startedMs_ ? budgetMs_ - (now - startedMs_) : 0;
    }

    void drain(const Transport &io, const QString &tx) {
        // The UART has no transaction IDs. Order the old notifications and this
        // barrier on the same BlueZ connection. Keep the receiver disarmed while
        // Qt delivers signals queued during StartNotify or the setting writes.
        const auto ping = QDBusMessage::createMethodCall(io.endpoint(), tx,
                                                        "org.freedesktop.DBus.Peer", "Ping");
        QDBusPendingCallWatcher fence(io.bus.asyncCall(ping, int(oasis_limits::callTimeout.count())));
        connect(&fence, &QDBusPendingCallWatcher::finished, &loop_, &QEventLoop::quit);
        if (!fence.isFinished())
            loop_.exec(QEventLoop::ExcludeUserInputEvents);
        require(fence.isFinished() && !fence.isError() && fence.reply().arguments().isEmpty(),
                "Keine eindeutige BlueZ-Bestätigung vor der OASIS-Anfrage.");
        QCoreApplication::sendPostedEvents(this);
    }

    void request(const Transport &io, const QString &tx, const QByteArray &payload,
                 Phase expected, std::chrono::milliseconds timeout) {
        drain(io, tx);
        // A device may notify before WriteValue returns. Only the first matching
        // packet in this window counts, and the write must also be acknowledged.
        const auto disarm = qScopeGuard([this] { phase_ = Phase::Idle; });
        startedMs_ = sample_clock::bootMs();
        budgetMs_ = timeout.count();
        require(startedMs_ >= 0, "OASIS-Zeitfenster nicht prüfbar.");
        phase_ = expected;
        io.write(tx, payload);
        const auto remaining = remainingMs();
        if (phase_ != Phase::Idle && remaining > 0)
            wait(std::chrono::milliseconds(remaining));
        require(remainingMs() > 0 && phase_ == Phase::Idle,
                expected == Phase::Firmware ? "Keine frische Firmware-Antwort. Keine Stellbefehle gesendet."
                                            : "Keine frische Antwort auf die Durchflussabfrage.");
    }

    void wait(std::chrono::milliseconds timeout) {
        QTimer timer;
        timer.setTimerType(Qt::PreciseTimer);
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, &loop_, &QEventLoop::quit);
        timer.start(timeout);
        loop_.exec(QEventLoop::ExcludeUserInputEvents);
    }

public:
    QString version;

    explicit Inbox(QString model) : model_(std::move(model)) {}

    void handshake(const Transport &io, const QString &tx) {
        version.clear();
        request(io, tx, oasis_limits::firmwareRequest, Phase::Firmware, oasis_limits::firmwareTimeout);
        require(!version.isEmpty(), "Keine gültige Firmware-Antwort. Keine Stellbefehle gesendet.");
    }

    std::optional<int> queryFlow(const Transport &io, const QString &tx, QJsonObject &out) {
        flow.reset();
        try {
            request(io, tx, lct::frame(lct::Code::MeterQuery, lct::off), Phase::Meter, oasis_limits::meterTimeout);
            return flow;
        } catch (const Error &e) {
            // A notification alone is insufficient if BlueZ rejected WriteValue.
            out["meter_error"] = e.message;
            return std::nullopt;
        }
    }

public slots:
    void changed(const QString &iface, const QVariantMap &changed, const QStringList &) {
        if (phase_ == Phase::Idle || iface != charIface || remainingMs() <= 0 ||
            changed.value("Value").metaType().id() != QMetaType::QByteArray)
            return;
        const auto data = changed.value("Value").toByteArray();
        if (phase_ == Phase::Firmware) {
            const auto response = lct::firmware(data, model_);
            if (response.isEmpty())
                return;
            version = response;
        } else {
            const auto response = lct::meterReply(data, model_);
            if (!response)
                return;
            flow = response;
        }
        phase_ = Phase::Idle;
        loop_.quit();
    }
};

Channels resolve(const Transport &io, const Device &target) {
    const QDeadlineTimer deadline(oasis_limits::resolveTimeout);
    do {
        const auto objects = io.objects();
        const auto current = lookup(objects, target.address);
        require(current.model == target.model && current.path == target.path, "Bluetooth-Gerät hat gewechselt.");
        if (current.connected && current.resolved)
            return channels(objects, current.path);
        std::this_thread::sleep_for(oasis_limits::retryInterval);
    } while (!deadline.hasExpired());
    throw Error{"Zeitüberschreitung bei der GATT-Dienstsuche."};
}

struct Request {
    QString action;
    QString target;
    int seconds = defaultSeconds;
    QList<QByteArray> frames;
    QJsonObject settings;
    bool preview = false;
    bool keepConnection = false;
    bool discoverSaved = false;
    sample_clock::Stamp connectionStart;
    qint64 sampleBootMs = -1;

    bool automatic() const { return action == "curve"; }
    bool connectedOnly() const { return automatic() || action == "watch"; }
    void requireContinuity() const {
        if (keepConnection)
            require(sample_clock::compare(connectionStart, sample_clock::currentStamp()) ==
                    sample_clock::Continuity::Continuous, "Verbindungsprüfung unterbrochen. Bitte neu verbinden.");
    }
    qint64 requireFreshSample() const {
        const auto now = sample_clock::bootMs();
        require(oasis_limits::freshCurve(sampleBootMs, now),
                "Kurvenmessung veraltet oder Zeitstempel ungültig. Neue Messung erforderlich.");
        return now;
    }
};

void requireConnected(const Device &current, const Device &target) {
    require(current.model == target.model && current.path == target.path && current.connected && current.resolved,
            "Die eigene OASIS muss bereits verbunden und bereit sein.");
}

// BlueZ owns a shared link, not a per-client connection handle. A confirmed
// Connect authorizes cleanup only for the same, still connected device.
void closeOpenedLink(const Transport &io, const Device &target) noexcept {
    try {
        if (io.currentOwner() != io.endpoint()) return;
        const auto current = lookup(io.objects(), target.address);
        if (current.model == target.model && current.path == target.path && current.connected)
            io.release(current.path, deviceIface, "Disconnect");
    } catch (const Error &) {
        // The link is no longer identifiable. Do not disconnect a replacement.
    }
}

void checkBinding(const Device &target, const QString &requested) {
    const auto saved = lct::savedBinding();
    require(saved && saved->matches(requested) && saved->model == target.model &&
            saved->address == target.address, "Die lokale OASIS-Zuordnung hat sich geändert.");
}

void confirmLink(const Transport &io, const Device &target, const Channels &uart) {
    // Verify after releasing our subscription. A device disappearance or
    // service replacement during the final response must not imply readiness.
    const auto reply = io.call(uart.rx, charIface, "StopNotify");
    require(reply.arguments().isEmpty(), "Unerwartete Bestätigung von BlueZ für StopNotify.");
    const auto live = io.objects();
    requireConnected(lookup(live, target.address), target);
    const auto confirmed = channels(live, target.path);
    require(confirmed.tx == uart.tx && confirmed.rx == uart.rx && io.currentOwner() == io.endpoint(),
            "Die OASIS-Verbindung hat sich während der Prüfung geändert.");
}

void writeSettings(const Transport &io, const Device &target, const QString &tx,
                   const Request &op, QJsonObject &out) {
    int accepted = 0;
    qint64 beganMs = -1;
    for (const auto &bytes : op.frames) {
        if (accepted)
            std::this_thread::sleep_for(oasis_limits::betweenFrames);
        if (op.automatic()) {
            requireConnected(lookup(io.objects(), target.address), target);
            if (!accepted) {
                out["failure_stage"] = "sample";
                beganMs = op.requireFreshSample();
            } else {
                // A long block or suspend between acknowledged writes ends the sequence.
                require(oasis_limits::freshCurve(beganMs, sample_clock::bootMs()),
                        "Kurvenübertragung zu lange unterbrochen.");
            }
        }
        // The UART cannot read back setpoints. Preserve each completed handoff
        // even if the next one times out or loses its D-Bus connection.
        if (!accepted)
            out["write_state"] = "uncertain";
        out["failure_stage"] = "write";
        io.write(tx, bytes);
        out["accepted_frames"] = ++accepted;
        out["write_state"] = "partial";
    }
    out["write_accepted"] = true;
    out["write_state"] = "accepted";
}

void session(Transport &io, const Device &seen, const Request &op, QJsonObject &out) {
    const auto objects = io.objects();
    const auto target = lookup(objects, seen.address);
    require(target.model == seen.model && target.path == seen.path, "Bluetooth-Gerät hat gewechselt.");
    if (op.keepConnection) {
        require(io.currentOwner() == io.endpoint(), "BlueZ hat gewechselt.");
        if (op.action == "connect") checkBinding(target, op.target);
        op.requireContinuity();
    }
    bool disconnect = false;
    const auto cleanup = qScopeGuard([&] {
        if (disconnect)
            closeOpenedLink(io, target);
    });
    if (op.connectedOnly()) {
        requireConnected(target, seen);
    } else if (!target.connected) {
        const auto reply = io.call(target.path, deviceIface, "Connect", {}, oasis_limits::connectTimeout);
        require(reply.arguments().isEmpty(), "Unerwartete Bestätigung von BlueZ für Connect.");
        disconnect = true;
    }
    out["failure_stage"] = "gatt";
    const auto uart = op.connectedOnly() ? channels(objects, target.path) : resolve(io, target);
    op.requireContinuity();
    Inbox inbox(target.model);
    require(io.bus.connect(io.endpoint(), uart.rx, properties, "PropertiesChanged", &inbox,
                           SLOT(changed(QString,QVariantMap,QStringList))),
            "BlueZ-Antworten lassen sich nicht abonnieren.");
    const auto started = io.call(uart.rx, charIface, "StartNotify");
    auto notify = qScopeGuard([&] { io.release(uart.rx, charIface, "StopNotify"); });
    require(started.arguments().isEmpty(), "Unerwartete Bestätigung von BlueZ für StartNotify.");
    out["failure_stage"] = "firmware";
    inbox.handshake(io, uart.tx);
    out["model"] = target.model;
    out["firmware"] = inbox.version;
    out["handshake"] = true;
    if (op.automatic()) {
        out["failure_stage"] = "sample";
        op.requireFreshSample();
        out["failure_stage"] = "pre_flow";
        const auto before = inbox.queryFlow(io, uart.tx, out);
        if (before)
            out["pre_flow_code"] = *before;
        require(before == lct::flowNormal,
                "Kurve angehalten. Vor der Übernahme fehlt die Bestätigung für normalen Durchfluss.");
    }
    if (!op.frames.isEmpty()) {
        // Never disconnect an active unit after a potentially effective write.
        disconnect = false;
        out["failure_stage"] = "write";
        writeSettings(io, target, uart.tx, op, out);
        out["failure_stage"] = "flow";
        if (op.action != "led")
            std::this_thread::sleep_for(oasis_limits::flowSettle);
    }
    if (op.keepConnection) out["failure_stage"] = "connection";
    if (op.connectedOnly() || op.keepConnection)
        requireConnected(lookup(io.objects(), target.address), target);
    out["failure_stage"] = "flow";
    const auto flow = inbox.queryFlow(io, uart.tx, out);
    if (op.connectedOnly())
        requireConnected(lookup(io.objects(), target.address), target);
    if (op.keepConnection) {
        // An idle pump may return a valid non-normal code. Missing flow
        // telemetry, however, cannot confirm a new persistent connection.
        require(flow.has_value(), "Keine gültige Durchflussantwort. Verbindung nicht bestätigt.");
        out["failure_stage"] = "gatt";
        notify.dismiss();
        confirmLink(io, target, uart);
        if (op.action == "connect") {
            out["failure_stage"] = "binding";
            checkBinding(target, op.target);
        }
        out["failure_stage"] = "connection";
        op.requireContinuity();
    }
    if (flow) {
        out["flow_code"] = *flow;
        out["flow_ok"] = *flow == lct::flowNormal;
    }
    out["ok"] = true;
    if (op.action == "led") {
        out["message"] = "LED-Befehl über GATT bestätigt. Der LED-Zustand ist nicht rücklesbar.";
        if (!flow)
            out["message"] = out.value("message").toString() + " Durchfluss unbekannt.";
        else if (*flow != lct::flowNormal)
            out["message"] = out.value("message").toString() +
                             QStringLiteral(" Normaler Durchfluss nicht bestätigt (Code %1).").arg(*flow);
    } else if (op.frames.isEmpty()) {
        if (!flow)
            out["message"] = "Firmware bestätigt. Durchfluss unbekannt.";
        else if (*flow == lct::flowNormal)
            out["message"] = QStringLiteral("Firmware und normaler Durchfluss bestätigt (Code %1).").arg(*flow);
        else
            out["message"] = QStringLiteral("Firmware bestätigt. Normaler Durchfluss nicht bestätigt (Code %1). "
                                            "Bei laufender Pumpe bitte Anschluss und Durchfluss prüfen.").arg(*flow);
    } else if ((flow && *flow != lct::flowNormal) || (op.automatic() && !flow)) {
        out["ok"] = false;
        out["message"] = "GATT-Schreibvorgänge bestätigt. Normaler Durchfluss nicht bestätigt. OASIS prüfen.";
    } else {
        out["message"] = flow ? "GATT und Durchfluss bestätigt. Drehzahlen sind nicht rücklesbar."
                              : "GATT bestätigt. Durchfluss und Drehzahlen unbekannt. OASIS vor Ort prüfen.";
    }
    if (op.action == "remember") {
        // Keep cleanup armed until the private binding is committed. A
        // failed save must not leave a newly opened, unregistered link.
        const Binding device{target.address, target.model, lct::newId()};
        out["failure_stage"] = "binding";
        lct::saveBinding(device);
        append(out, device.describe());
        out["message"] = "Eigene OASIS gespeichert. " + out.value("message").toString();
    }
    if (op.keepConnection) {
        disconnect = false;
        out["message"] = "OASIS verbunden. " + out.value("message").toString();
    }
    out["connection_retained"] = !disconnect;
}

int integer(const QString &text) {
    static const QRegularExpression pattern(QStringLiteral(R"(\A[0-9]+\z)"));
    require(text.size() <= oasis_limits::maxIntegerChars, "Zahl zu lang.");
    bool valid = false;
    const int value = text.toInt(&valid);
    require(valid && pattern.match(text).hasMatch(), "Ganzzahl erwartet.");
    return value;
}


bool validTarget(const QString &target) {
    const auto prefix = QString::fromLatin1(savedPrefix);
    return target == "saved" || (target.startsWith(prefix) && lct::validId(target.sliced(prefix.size()))) ||
           lct::validAddress(target);
}

QJsonObject localState() {
    const auto binding = lct::savedBinding();
    auto out = result(true, binding ? "Eigene OASIS lokal gespeichert." : "Keine eigene OASIS gespeichert.");
    out["saved"] = binding.has_value();
    if (binding)
        append(out, binding->describe());
    return out;
}

void parse(Request &op, const QStringList &args) {
    using namespace oasis_limits;
    op.action = args.value(argAction);
    op.target = args.value(argAddress);
    if (op.action == "scan") {
        require(args.size() <= scanArgs, "oasis scan [Sekunden]");
        if (args.size() == scanArgs)
            op.seconds = integer(args.at(argDuration));
        require(op.seconds >= minSeconds && op.seconds <= maxSeconds, "Scanzeit muss 1 bis 30 Sekunden betragen.");
    } else if (op.action == "saved") {
        require(args.size() == 1, "oasis saved");
    } else if (op.action == "forget") {
        require(args.last() == "--apply" && (args.size() == forgetArgs ||
                (args.size() == strictForgetArgs && op.target.startsWith(savedPrefix) && validTarget(op.target))),
                "oasis forget [saved:ID] --apply");
        if (args.size() == forgetArgs)
            op.target.clear();
    } else if (op.action == "remember") {
        op.keepConnection = args.size() == withLinkOptionArgs && args.at(argLinkOption) == "--connect";
        require((args.size() == rememberArgs || op.keepConnection) && lct::validId(op.target) && args.last() == "--apply",
                "Nur die eigene OASIS auswählen. Aufruf mit oasis remember TOKEN [--connect] --apply");
    } else if (op.action == "connect") {
        op.discoverSaved = args.size() == withLinkOptionArgs && args.at(argLinkOption) == "--discover";
        require((args.size() == connectArgs || op.discoverSaved) && op.target.startsWith(savedPrefix) &&
                validTarget(op.target) && args.last() == "--apply", "oasis connect saved:ID [--discover] --apply");
        op.keepConnection = true;
    } else if (op.action == "status") {
        require(args.size() == statusArgs && validTarget(op.target), "oasis status saved");
    } else if (op.action == "watch") {
        require(args.size() == statusArgs && op.target.startsWith(savedPrefix) && validTarget(op.target),
                "oasis watch saved:ID");
    } else if (op.action == "led") {
        require(args.size() == ledArgs && validTarget(op.target) &&
                (op.target.startsWith(savedPrefix) || op.target == "saved"),
                "oasis led saved:ID Modus R G B --dry-run|--apply");
        op.preview = args.last() == "--dry-run";
        require(op.preview || (args.last() == "--apply" && op.target.startsWith(savedPrefix)),
                "LED nur mit eigener Zuordnungs-ID und --apply senden.");
        const auto effect = args.at(argEffect);
        const int red = integer(args.at(argRed));
        const int green = integer(args.at(argGreen));
        const int blue = integer(args.at(argBlue));
        const auto command = lct::headLed(effect, red, green, blue);
        require(!command.isEmpty(), "LED-Modus oder RGB ungültig. Werte 0 bis 255, bei off nur 0 0 0.");
        op.frames = {command};
        op.settings = {{"led_mode",effect}, {"red",red}, {"green",green}, {"blue",blue}, {"dry_run",op.preview}};
    } else if (op.action == "set" || op.automatic()) {
        if (op.automatic()) {
            require(args.size() == curveArgs && op.target.startsWith(savedPrefix) && validTarget(op.target)
                    && args.last() == "--apply", "oasis curve saved:ID Lüfter Pumpe BOOTTIME_MS --apply");
            const auto stamp = args.at(argSampleBootMs);
            bool valid = false;
            op.sampleBootMs = stamp.toLongLong(&valid);
            require(valid && stamp == QString::number(op.sampleBootMs) && op.sampleBootMs > 0,
                    "Ungültiger Kurvenzeitstempel.");
        } else {
            require(args.size() == setArgs && validTarget(op.target), "oasis set saved Lüfter Pumpe --dry-run|--apply");
            const auto mode = args.at(argMode);
            require(mode == "--apply" || mode == "--dry-run", "Explizit --dry-run oder --apply angeben.");
            op.preview = mode == "--dry-run";
        }
        const int fan = integer(args.at(argFan));
        const int pump = integer(args.at(argPump));
        op.frames = lct::controls(fan, pump);
        require(!op.frames.isEmpty(), "Lüfter 50 bis 100 %, Pumpe 60 bis 100 %.");
        op.settings = {{"fan_pct",fan}, {"pump_pct",pump}, {"pump_volts",lct::pumpVolts},
                       {"dry_run",op.preview}};
        if (op.automatic())
            op.settings["sample_boot_ms"] = op.sampleBootMs;
    } else {
        op.action.clear();
        throw Error{"oasis scan | saved | remember | connect | forget | status | watch | set | led | curve"};
    }
}

QJsonObject preview(const Request &op) {
    QJsonArray bytes;
    for (const auto &frame : op.frames)
        bytes.append(QString::fromLatin1(frame.toHex(' ')));
    auto out = op.settings;
    out["frames"] = bytes;
    out["ok"] = true;
    out["write_accepted"] = false;
    out["message"] = "Vorschau ohne Bluetooth-Zugriff. Keine Werte gesendet.";
    return out;
}

void transact(const Request &op, const QString &runtime, QJsonObject &out) {
    if (op.action == "forget") {
        if (!op.target.isEmpty()) {
            const auto binding = lct::savedBinding();
            require(binding && binding->matches(op.target), "Die Zuordnung hat sich geändert. Erst erneut prüfen.");
        }
        lct::replaceTickets(runtime, {});
        lct::forgetBinding();
        out = result(true, "Lokale Zuordnung entfernt. Bluetooth bleibt unverändert.");
        out["saved"] = false;
        return;
    }
    const auto own = lct::savedBinding();
    QString ticket;
    if (op.action == "remember") {
        require(!own, "Es ist bereits eine OASIS gespeichert. Erst lokal vergessen.");
        ticket = lct::takeTicket(runtime, op.target);
    } else if (op.action == "scan") {
        lct::replaceTickets(runtime, {});
    } else {
        require(own.has_value(), "Keine eigene OASIS gespeichert. Erst suchen und zuordnen.");
        require(own->matches(op.target), "Dieses Gerät ist nicht zugeordnet. Keine Verbindung hergestellt.");
        append(out, own->describe());
    }

    if (op.automatic()) {
        out["failure_stage"] = "sample";
        op.requireFreshSample();
    }
    out["failure_stage"] = "bluez";
    Transport io;
    io.bind();
    if (op.action == "scan") {
        out = scan(io, op.seconds, own, runtime);
        return;
    }

    // A saved connection attempt must not scan without explicit approval.
    // Curve and watch still require an existing live link.
    out["failure_stage"] = "connection";
    const bool knownOnly = op.connectedOnly() || (op.action == "connect" && !op.discoverSaved);
    const auto selected = knownOnly ? lookup(io.objects(), own->address) : selectLive(io, own, op.target, ticket);
    if (knownOnly)
        require(selected.model == own->model, "Gespeichertes OASIS-Modell hat gewechselt.");
    if (op.connectedOnly())
        require(selected.connected && selected.resolved, "Die eigene OASIS ist nicht verbunden oder noch nicht bereit.");
    session(io, selected, op, out);
}

void execute(const Request &op, QJsonObject &out) {
    if (op.preview) {
        out = preview(op);
        return;
    }
    if (op.action == "saved") {
        out = localState(); // atomic file read, no lockfile or system bus on UI startup
        return;
    }
    require(QCoreApplication::instance(), "Qt-Anwendung fehlt.");
    const auto runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    require(!runtime.isEmpty(), "Kein Laufzeitverzeichnis für die OASIS-Sperre verfügbar.");
    QLockFile lock(runtime + "/keytempcontrol-oasis.lock");
    lock.setStaleLockTime(0); // never steal a lock just because a BLE operation takes time
    out["failure_stage"] = "lock";
    require(lock.tryLock(), "Die OASIS ist belegt oder die Sperrdatei konnte nicht angelegt werden.");
    out["failure_stage"] = "binding";
    transact(op, runtime, out);
}

} // namespace

QJsonObject oasis(const QStringList &args) {
    Request op;
    QJsonObject out;
    try {
        parse(op, args);
        if (op.keepConnection) op.connectionStart = sample_clock::currentStamp();
        execute(op, out);
    } catch (const Error &e) {
        out["ok"] = false;
        if (out.value("write_accepted").toBool())
            out["message"] = "GATT bestätigt. Durchfluss unbekannt. OASIS vor Ort prüfen. " + e.message;
        else if (out.contains("write_state"))
            out["message"] = "Teilübertragung möglich. OASIS vor Ort prüfen. " + e.message;
        else
            out["message"] = e.message;
    }
    if (out["ok"].toBool()) out.remove("failure_stage");
    out["action"] = op.action;
    if (op.action == "led" || op.connectedOnly() || op.action == "set" ||
        op.action == "status" || op.action == "remember" || op.action == "connect") {
        append(out, op.settings);
        out["expected_frames"] = op.frames.size();
        if (!out.contains("write_state"))
            out["write_state"] = "not_sent";
        if (!out.contains("accepted_frames"))
            out["accepted_frames"] = 0;
        if (!out.contains("write_accepted"))
            out["write_accepted"] = false;
        if (!out.contains("handshake"))
            out["handshake"] = false;
        if (!out.contains("flow_ok"))
            out["flow_ok"] = QJsonValue::Null;
        out["setpoints_verified"] = false;
        if (op.action == "led")
            out["led_verified"] = false;
        if (op.automatic() && !out.contains("pre_flow_code"))
            out["pre_flow_code"] = QJsonValue::Null;
    }
    return out;
}

} // namespace ktc

#include "oasis.moc"
