#pragma once
#include <QJsonObject>
#include <memory>
#include <optional>

namespace ktc {
// Nullopt is read only. Only the exact launcher managed by this installation
// may be removed. Never enable fan control, recording or a background service.
[[nodiscard]] QJsonObject autostart(std::optional<bool> enable=std::nullopt);
// A second launcher invocation or a crash must not re-arm this login.
[[nodiscard]] bool reserveLoginAttempt();
// Pin the actual approved file for one attempt. Recreating an identical
// launcher after withdrawal must not revive an outstanding login request.
struct LoginEntry;
using LoginPermit=std::shared_ptr<const LoginEntry>;
namespace curve { struct Curve; }
// Save under the same interprocess lock as consent changes. Revoke any
// nonmatching or inactive authorization before publishing the edited curve.
[[nodiscard]] bool saveEditedCurve(const curve::Curve &draft,QString &error);

// Pin the unapproved launcher while the user decides. The approval is valid
// only for that installation and the exact saved curve shown in the prompt.
[[nodiscard]] LoginPermit pinLoginPrompt();
[[nodiscard]] QJsonObject approveLogin(const LoginPermit &prompt,const QJsonObject &expectedCurve);

// Consent applies only to the exact saved curve, independently of starting the GUI.
[[nodiscard]] QJsonObject loginFans(std::optional<bool> enable=std::nullopt,
                                    const QJsonObject &expectedCurve={},LoginPermit *permit=nullptr);

// Short, nonblocking shared lock against autostart and consent changes.
// Hold only across the local dispatch or acceptance decision, never an ioctl.
class LoginGuard final {
public:
    LoginGuard(const LoginPermit &permit,const QJsonObject &expectedCurve);
    ~LoginGuard();
    LoginGuard(const LoginGuard &)=delete;
    LoginGuard &operator=(const LoginGuard &)=delete;
    [[nodiscard]] bool valid() const { return folder_>=0; }
private:
    int folder_=-1;
};
}
