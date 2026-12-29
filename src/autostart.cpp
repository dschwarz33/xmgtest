#include "autostart.hpp"
#include "curve.hpp"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace ktc {
struct LoginEntry final {
    explicit LoginEntry(int fd):descriptor(fd) {}
    ~LoginEntry() {::close(descriptor);}
    LoginEntry(const LoginEntry &)=delete;
    LoginEntry &operator=(const LoginEntry &)=delete;
    const int descriptor;
};

namespace {
constexpr auto fileName="xmg-thermik.desktop";
constexpr auto binding="X-KTC-ApprovedCurveSHA256=";
constexpr auto conflict="Der Autostart-Eintrag stammt nicht von dieser Installation oder wurde geändert. Er bleibt erhalten.";
constexpr auto directoryError="Der Autostart-Ordner ist nicht sicher zugänglich.";
constexpr auto writeError="Der Autostart konnte nicht geändert werden.";
constexpr auto unsafeMode=S_IWGRP|S_IWOTH;
constexpr auto algorithm=QCryptographicHash::Sha256;
const auto hashLength=2*QCryptographicHash::hashLength(algorithm);
enum class Setting { Application, Fans };

QJsonObject failure(const QString &message) {
    return {{"ok",false},{"enabled",QJsonValue()},{"message",message}};
}
QByteArray launcher(const QString &program) {
    // Quote one absolute path. Never interpolate desktop field codes or escapes.
    for (const auto c:program)
        if (!c.isPrint() || QStringLiteral("\\\"`$%").contains(c)) return {};
    return QStringLiteral("[Desktop Entry]\nType=Application\nName=XMG Thermik\n"
                         "Exec=\"%1\" --autostart\nIcon=keytempcontrol\n"
                         "Terminal=false\nStartupNotify=false\nX-KTC-Managed=true\n")
        .arg(program).toUtf8();
}
QByteArray digest(const QJsonObject &values) {
    return QCryptographicHash::hash(QJsonDocument(values).toJson(QJsonDocument::Compact),algorithm).toHex();
}

// The launch entry and optional consent live together. Disabling autostart
// therefore revokes consent, including across a later reinstallation.
struct Entry {
    bool installed=false;
    QByteArray approved;
    struct stat info{};

    bool read(int dir,const QByteArray &base,LoginPermit *permit=nullptr) {
        const int fd=::openat(dir,fileName,O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW);
        if (fd<0) return errno==ENOENT;
        auto closeFile=qScopeGuard([fd]{::close(fd);});
        QFile file;
        const auto prefix=base+binding;
        const auto maximum=prefix.size()+hashLength+1;
        if (::fstat(fd,&info)!=0 || !S_ISREG(info.st_mode) || info.st_uid!=::geteuid() ||
            info.st_nlink!=1 || (info.st_mode&unsafeMode) || info.st_size>maximum ||
            !file.open(fd,QIODevice::ReadOnly)) return false;
        const auto bytes=file.read(maximum+1);
        if (bytes.size()!=info.st_size || file.error()!=QFile::NoError) return false;
        installed=true;
        if (bytes!=base) {
            if (bytes.size()!=maximum || !bytes.startsWith(prefix) || !bytes.endsWith('\n')) return false;
            approved=bytes.mid(prefix.size(),hashLength);
            if (!std::all_of(approved.cbegin(),approved.cend(),[](char c){
                return (c>='0' && c<='9') || (c>='a' && c<='f');
            })) return false;
        }
        if (permit) {
            *permit=std::make_shared<LoginEntry>(fd);
            closeFile.dismiss();
        }
        return true;
    }
    bool matches(const LoginPermit &pinned) const {
        struct stat original{};
        return pinned && ::fstat(pinned->descriptor,&original)==0 && original.st_nlink==1 &&
               info.st_dev==original.st_dev && info.st_ino==original.st_ino;
    }
    bool sameFile(int dir) const {
        struct stat current{};
        return ::fstatat(dir,fileName,&current,AT_SYMLINK_NOFOLLOW)==0 &&
               current.st_dev==info.st_dev && current.st_ino==info.st_ino;
    }
    QByteArray encoded(const QByteArray &base) const {
        if (!installed) return {};
        return approved.isEmpty()?base:base+binding+approved+'\n';
    }
    QJsonObject describe(Setting setting) const {
        const bool configured=!approved.isEmpty();
        if (setting==Setting::Application)
            return {{"ok",true},{"enabled",installed},{"fan_consent",configured},
                    {"message",installed?"XMG Thermik startet bei der Anmeldung im Infobereich.":"Autostart ist ausgeschaltet."}};
        QJsonObject out{{"ok",true},{"enabled",false},{"configured",configured},
                        {"message","Beim Anmelden bleibt die Regelung beim Mainboard."}};
        if (!configured) return out;
        QString error;
        const auto saved=curve::loadSaved(error);
        if (!saved || digest(curve::toJson(*saved))!=approved) {
            out["message"]="Gespeicherte Kurve fehlt oder wurde geändert. Keine automatische Übernahme.";
            return out;
        }
        out["enabled"]=true;
        out["curve"]=curve::toJson(*saved);
        out["message"]="Bei der nächsten Anmeldung wird die bestätigte Kurve nach erfolgreicher Prüfung übernommen.";
        return out;
    }
};

QString folderProblem(int folder,bool writing) {
    struct stat info{};
    if (::fstat(folder,&info)!=0 || info.st_uid!=::geteuid() || (info.st_mode&unsafeMode))
        return directoryError;
    if (::flock(folder,(writing?LOCK_EX:LOCK_SH)|LOCK_NB)!=0)
        return "Autostart ist gerade belegt. Bitte erneut versuchen.";
    return {};
}

// Cooperating writers always lock the launcher directory before the curve
// directory. Neither operation waits for an opposing file lock.
enum class Access { Read, Write, WriteCreateDirectory };
struct LockedLauncher final {
    QString dir;
    QByteArray base;
    int folder=-1;
    Entry before;

    LockedLauncher()=default;
    ~LockedLauncher() {if (folder>=0) ::close(folder);}
    LockedLauncher(const LockedLauncher &)=delete;
    LockedLauncher &operator=(const LockedLauncher &)=delete;

    QString open(Access access,LoginPermit *permit=nullptr) {
        const auto root=QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
        if (!QDir::isAbsolutePath(root)) return directoryError;
        dir=root+"/autostart";
        base=launcher(QCoreApplication::applicationDirPath()+"/xmg-thermik");
        if (base.isEmpty()) return "Der Installationspfad ist für den Autostart ungeeignet.";
        const bool create=access==Access::WriteCreateDirectory;
        if (create && !QDir().mkpath(dir)) return directoryError;
        folder=::open(QFile::encodeName(dir).constData(),O_DIRECTORY|O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
        if (folder<0) {
            if (errno==ENOENT && !create) return {};
            return directoryError;
        }
        if (const auto error=folderProblem(folder,access!=Access::Read); !error.isEmpty()) return error;
        if (!before.read(folder,base,permit)) return conflict;
        return {};
    }

    QJsonObject replace(Setting setting,const QByteArray &bytes) const {
        if (folder<0) return failure(directoryError);
        if (bytes.isEmpty()) {
            if (!before.sameFile(folder) || ::unlinkat(folder,fileName,0)!=0) return failure(writeError);
        } else {
            QTemporaryFile temp(dir+"/.xmg-thermik-XXXXXX");
            if (!temp.open() || !temp.setPermissions(QFile::ReadOwner|QFile::WriteOwner) ||
                temp.write(bytes)!=bytes.size() || !temp.flush() ||
                (before.installed && !before.sameFile(folder)) ||
                ::renameat2(AT_FDCWD,QFile::encodeName(temp.fileName()).constData(),folder,fileName,
                            before.installed?0:RENAME_NOREPLACE)!=0) return failure(writeError);
            temp.setAutoRemove(false);
        }
        Entry after;
        if (!after.read(folder,base)) return failure(conflict);
        if (after.encoded(base)!=bytes) return failure(writeError);
        return after.describe(setting);
    }
};

QJsonObject manage(Setting setting,std::optional<bool> enable,const QJsonObject &expected={},
                   LoginPermit *permit=nullptr,const LoginPermit &prompt={}) {
    const auto program=QCoreApplication::applicationDirPath()+"/xmg-thermik";
    if (enable.value_or(false)) {
        const QFileInfo exe(program);
        if (!exe.isFile() || !exe.isExecutable() || exe.isSymLink())
            return failure("XMG Thermik ist neben ktc nicht als Programm installiert.");
    }
    LockedLauncher file;
    const auto access=!enable ? Access::Read :
        setting==Setting::Application && *enable ? Access::WriteCreateDirectory : Access::Write;
    if (const auto error=file.open(access,enable ? nullptr : permit); !error.isEmpty())
        return failure(error);
    const auto &before=file.before;
    if (!enable) return before.describe(setting);
    QByteArray bytes=file.base;
    if (setting==Setting::Application) {
        if (before.installed==*enable) return before.describe(setting);
        if (!*enable) bytes.clear();
    } else if (*enable) {
        if (!before.installed) return failure("Zuerst den Autostart einschalten.");
        if (prompt && (!before.matches(prompt) || !before.approved.isEmpty()))
            return failure("Der Autostart hat sich geändert. Bitte die Freigabe erneut prüfen.");
        QString error;
        const auto saved=curve::loadSaved(error);
        if (!saved) return failure(error);
        if (expected!=curve::toJson(*saved)) return failure("Die Kurve wurde geändert. Bitte neu laden und prüfen.");
        const auto approved=digest(expected);
        if (before.approved==approved) return before.describe(setting);
        bytes+=binding+approved+'\n';
    } else if (before.approved.isEmpty()) return before.describe(setting);

    const auto result=file.replace(setting,bytes);
    if (result["ok"]!=true) return result;
    return result["enabled"].toBool()==*enable ? result : failure(writeError);
}
}
bool saveEditedCurve(const curve::Curve &draft,QString &error) {
    if (!curve::valid(draft)) {
        error="Die Lüfterkurve ist ungültig.";
        return false;
    }
    LockedLauncher file;
    error=file.open(Access::WriteCreateDirectory);
    if (!error.isEmpty()) return false;
    if (!file.before.approved.isEmpty() && file.before.describe(Setting::Fans)["curve"]!=curve::toJson(draft)) {
        const auto state=file.replace(Setting::Fans,file.base);
        if (state["ok"]!=true || state["configured"]!=false) {
            error=state["message"].toString(writeError);
            return false;
        }
    }
    return curve::save(draft,error);
}
LoginPermit pinLoginPrompt() {
    LoginPermit prompt;
    LockedLauncher file;
    if (!file.open(Access::Read,&prompt).isEmpty() || !file.before.approved.isEmpty()) return {};
    return prompt;
}
QJsonObject approveLogin(const LoginPermit &prompt,const QJsonObject &expected) {
    if (!prompt) return failure("Autostart konnte nicht geprüft werden.");
    return manage(Setting::Fans,true,expected,nullptr,prompt);
}
QJsonObject autostart(std::optional<bool> enable) {
    return manage(Setting::Application,enable);
}
bool reserveLoginAttempt() {
    const auto dir=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (dir.isEmpty() || !QDir::isAbsolutePath(dir)) return false;
    // XDG_RUNTIME_DIR is session storage. If the session ID is unavailable,
    // allow at most one attempt for the lifetime of the runtime directory.
    const auto id=QCryptographicHash::hash(qgetenv("XDG_SESSION_ID"),algorithm).toHex();
    QFile attempt(dir+"/ktc-login-"+QString::fromLatin1(id));
    return attempt.open(QIODevice::WriteOnly|QIODevice::NewOnly);
}
QJsonObject loginFans(std::optional<bool> enable,const QJsonObject &expected,LoginPermit *permit) {
    if (permit) permit->reset();
    const auto result=manage(Setting::Fans,enable,expected,permit);
    if (permit && result["enabled"]!=true) permit->reset();
    return result;
}

LoginGuard::LoginGuard(const LoginPermit &permit,const QJsonObject &expected) {
    if (!permit || expected.isEmpty()) return;
    LockedLauncher file;
    const auto &current=file.before;
    if (!file.open(Access::Read).isEmpty() || file.folder<0 || !current.matches(permit) ||
        current.describe(Setting::Fans)["curve"]!=expected || !current.sameFile(file.folder)) return;
    folder_=std::exchange(file.folder,-1);
}
LoginGuard::~LoginGuard() {
    if (folder_>=0) ::close(folder_);
}
}
