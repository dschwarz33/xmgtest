#pragma once
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusReply>
#include <functional>

namespace ktc {
// Only surface an existing window. This interface exposes no controls, paths
// or files. Private session clients can request one of the launcher's views.
class WindowActivation final : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface","de.ktc.Window1")
public:
    std::function<void(const QString &)> showPage;
    bool claim() {
        if (!bus.isConnected()) return true; // A desktop without a session bus still works.
        if (!bus.registerObject(path,this,QDBusConnection::ExportScriptableSlots)) return false;
        owner=bus.registerService(name);
        if (!owner) bus.unregisterObject(path);
        return owner;
    }
    ~WindowActivation() override {
        if (!owner) return;
        bus.unregisterService(name);
        bus.unregisterObject(path);
    }
    bool forward(const QString &page) const {
        auto call=QDBusMessage::createMethodCall(name,path,name,"Activate");
        call.setAutoStartService(false);
        call<<page;
        const QDBusReply<bool> reply=bus.call(call,QDBus::Block,timeoutMs);
        return reply.isValid() && reply.value();
    }
public slots:
    Q_SCRIPTABLE bool Activate(const QString &page) {
        if (!showPage || !(page.isEmpty() || page=="--diagnostics" || page=="--curves" ||
                         page=="--benchmark" || page=="--energy")) return false;
        showPage(page);
        return true;
    }
private:
    static constexpr int timeoutMs=4000;
    static constexpr auto name="de.ktc.Window1",path="/Window";
    QDBusConnection bus=QDBusConnection::sessionBus();
    bool owner=false;
};
}
