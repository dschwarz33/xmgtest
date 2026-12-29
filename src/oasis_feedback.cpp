#include "oasis_feedback.hpp"
#include "oasis_panel_limits.h"
#include "oasis_protocol.hpp"
#include "oasis_store.hpp"

namespace ktc::oasis_panel {
bool validLabel(const QString &label) {
    static const QRegularExpression mask(QStringLiteral(R"(\A(?:LCT21001|LCT22002) · …:[0-9A-Fa-f]{2}:[0-9A-Fa-f]{2}\z)"));
    return mask.match(label).hasMatch();
}
Identity binding(const QJsonObject &reply) {
    const auto id=reply["id"].toString();
    const auto model=reply["model"].toString();
    const auto label=reply["label"].toString();
    if (reply["saved"]!=true || !lct::validId(id) || !validLabel(label) ||
        (model!=lct::mk1 && model!=lct::mk2) || !label.startsWith(model)) return {};
    return {"saved:"+id,label,model};
}
bool Feedback::usable() const {
    return (delivery==Delivery::None || delivery==Delivery::Accepted) && !firmware.isEmpty();
}
Feedback evaluate(const QStringList &request,const QJsonObject &reply) {
    const auto action=request.value(actionIndex);
    if (reply["action"]!=action || !reply["ok"].isBool()) return {};
    const bool led=action=="led",curve=action=="curve";
    const bool write=led || curve || action=="set";
    if (!write && action!="connect" && action!="watch" && action!="status" && action!="remember") return {};
    Feedback result;
    result.expected=write?(led?lightingFrames:coolingFrames):0;
    result.accepted=reply["accepted_frames"].toInt(-1);
    if (reply["expected_frames"]!=result.expected || result.accepted<0 ||
        result.accepted>result.expected || reply["setpoints_verified"]!=false) return {};
    const auto state=reply["write_state"].toString();
    if (!write) {
        if (state!="not_sent" || reply["write_accepted"]!=false || reply["ok"]!=true) return {};
        result.delivery=Delivery::None;
    } else {
        if (request.last()!="--apply" || reply["dry_run"]!=false) return {};
        const auto echoed=[&](const char *name,int index) {
            return reply[name].isDouble() && QString::number(reply[name].toInteger(-1))==request.value(index);
        };
        if (led) {
            if (reply["led_verified"]!=false || reply["led_mode"]!=request.value(modeIndex) ||
                !echoed("red",redIndex) || !echoed("green",greenIndex) || !echoed("blue",blueIndex)) return {};
        } else {
            if (!echoed("fan_pct",fanIndex) || !echoed("pump_pct",pumpIndex) ||
                reply["pump_volts"]!=lct::pumpVolts || (curve && !echoed("sample_boot_ms",stampIndex))) return {};
        }
        if (state!="accepted") {
            if (reply["ok"]!=false || reply["write_accepted"]!=false || result.accepted==result.expected) return {};
            if (state=="partial" && result.accepted>0) result.delivery=Delivery::Partial;
            if (state=="uncertain" && !result.accepted) result.delivery=Delivery::Uncertain;
            if (state=="not_sent" && !result.accepted) result.delivery=Delivery::NotSent;
            return result;
        }
        if (result.accepted!=result.expected || reply["write_accepted"]!=true ||
            (curve && reply["pre_flow_code"]!=lct::flowNormal)) return {};
        result.delivery=Delivery::Accepted;
    }
    const auto firmware=reply["firmware"].toString();
    if (reply["handshake"]!=true || firmware.isEmpty() ||
        lct::firmware(firmware.toLatin1(),reply["model"].toString())!=firmware) return {};
    result.firmware=firmware;
    const auto code=reply["flow_code"];
    if (code.isUndefined() || code.isNull()) {
        if (!reply["flow_ok"].isNull()) return {};
    } else {
        const int value=code.toInt(-1);
        if (value<0 || value>maxCode || reply["flow_ok"]!=(value==lct::flowNormal)) return {};
        result.flow=value;
    }
    if ((action=="connect" || (action=="remember" && request.contains("--connect"))) &&
        (!result.flow || reply["connection_retained"]!=true)) return {};
    return result;
}
}
