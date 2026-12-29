#pragma once

#include "oasis_limits.h"
#include <QByteArray>
#include <QList>
#include <QRegularExpression>
#include <QString>
#include <optional>

namespace ktc::lct {

// Uniwill LCT21001 and LCT22002. Sources and limitations in docs/OASIS.md.
inline constexpr auto service = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
inline constexpr auto tx = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";
inline constexpr auto rx = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";
inline constexpr auto mk1 = "LCT21001";
inline constexpr auto mk2 = "LCT22002";
inline constexpr int minPump = 60; // shared lower bound for both generations
inline constexpr int minFan = 50;  // conservative application limit for manual operation
inline constexpr int maxDuty = 100;
inline constexpr int flowNormal = 2;
inline constexpr int startByte = 0xfe;
inline constexpr int endByte = 0xef;
inline constexpr int on = 1;
inline constexpr int off = 0;
inline constexpr int unused = 0;
inline constexpr int pumpVolts = 8;
inline constexpr int vendorPump8V = 0x03;
inline constexpr int frameSize = 8;
inline constexpr int opcodeIndex = 1;
inline constexpr int meterIndex = 3;
inline constexpr int minFirmwareLength = 18;
inline constexpr int maxFirmwareLength = 64;

enum class Code { Enable = 0x1a, Fan = 0x1b, Pump = 0x1c, HeadLed = oasis_limits::headLedOpcode,
                  MeterUpdate = 0x31, MeterQuery = 0x32 };

inline QString modelForName(const QString &name) {
    // Device1.Name is the remote device name. BlueZ Alias is user-editable.
    for (const auto model : {mk1, mk2}) {
        if (name == model || name == QStringLiteral("CoolingSystem ") + model)
            return QString::fromLatin1(model);
    }
    return {};
}

inline bool validAddress(const QString &s) {
    static const QRegularExpression pattern(QStringLiteral(R"(\A(?:[A-Fa-f0-9]{2}:){5}[A-Fa-f0-9]{2}\z)"));
    return pattern.match(s).hasMatch() && s != "00:00:00:00:00:00" &&
           s.compare("FF:FF:FF:FF:FF:FF", Qt::CaseInsensitive) != 0;
}

inline QByteArray frame(Code code, int state, int first = unused, int second = unused,
                        int third = unused, int fourth = unused) {
    QByteArray bytes;
    bytes.reserve(frameSize);
    for (const int b : {startByte, static_cast<int>(code), state, first, second, third, fourth, endByte})
        bytes.append(static_cast<char>(b));
    return bytes;
}

// LCT21001.ts writeRGB: head LED only. No Enable, Save or pump / fan side effects.
inline QByteArray headLed(const QString &mode, int red, int green, int blue) {
    using oasis_limits::LedMode;
    for (const int channel : {red, green, blue})
        if (channel < 0 || channel > oasis_limits::maxChannel)
            return {};
    if (mode == "off")
        return red == 0 && green == 0 && blue == 0 ? frame(Code::HeadLed, off) : QByteArray{};
    LedMode effect;
    if (mode == "static")
        effect = LedMode::Static;
    else if (mode == "breathe")
        effect = LedMode::Breathe;
    else if (mode == "colorful")
        effect = LedMode::Colorful;
    else if (mode == "breathe-color")
        effect = LedMode::BreatheColor;
    else
        return {};
    return frame(Code::HeadLed, on, red, green, blue, static_cast<int>(effect));
}

inline QList<QByteArray> controls(int fan, int pump) {
    if (pump < minPump || pump > maxDuty || fan < minFan || fan > maxDuty)
        return {};
    return {frame(Code::Enable, on), frame(Code::Pump, on, pump, vendorPump8V), frame(Code::Fan, on, fan)};
}

inline std::optional<int> meter(const QByteArray &data, const QString &model = {}) {
    // A compact reply is model-specific. Never interpret a truncated legacy
    // frame or the unsolicited 0x31 notification as an Mk2 query response.
    const bool compact = model == mk2 && data.size() == oasis_limits::compactMeterBytes &&
                         data.at(opcodeIndex) == static_cast<char>(Code::MeterQuery) &&
                         static_cast<unsigned char>(data.at(oasis_limits::compactMarkerIndex)) == oasis_limits::compactMarker;
    if ((!compact && data.size() != frameSize) || data.front() != static_cast<char>(startByte) ||
        data.back() != static_cast<char>(endByte))
        return std::nullopt;
    const char code = data.at(opcodeIndex);
    if (code != static_cast<char>(Code::MeterQuery) && code != static_cast<char>(Code::MeterUpdate))
        return std::nullopt;
    return static_cast<unsigned char>(data.at(meterIndex));
}

inline std::optional<int> meterReply(const QByteArray &data, const QString &model) {
    // A spontaneous update (0x31) never acknowledges the outstanding query.
    if (data.size() <= opcodeIndex || data.at(opcodeIndex) != static_cast<char>(Code::MeterQuery))
        return std::nullopt;
    // Only the documented zero-padded full frame may authorize automatic control.
    if (data.size() == frameSize) {
        for (int i = meterIndex + 1; i < frameSize - 1; ++i)
            if (data.at(i) != unused)
                return std::nullopt;
    }
    return meter(data, model);
}

inline QString firmware(QByteArray payload, const QString &model) {
    if ((model != mk1 && model != mk2) || payload.size() > maxFirmwareLength)
        return {};
    while (payload.endsWith('\0'))
        payload.chop(1);
    const auto text = QString::fromLatin1(payload.trimmed());
    if (text.size() < minFirmwareLength || text.size() > maxFirmwareLength ||
        text.contains(model == mk1 ? mk2 : mk1, Qt::CaseInsensitive))
        return {};
    // The LCT22002 replies to "sw" with a four-part MCU version, without
    // the device name. Accept this exact layout only for that selected model.
    if (model == mk2) {
        static const QRegularExpression mcu(
            QStringLiteral(R"(\AMCU F/W Version: [0-9]+\.[0-9]+\.[0-9]+\.[0-9]+\z)"));
        if (mcu.match(text).hasMatch())
            return text;
    }
    // Example firmware reply: CoolingSystem FW V1.00.00. Never trust cached Value.
    static const QRegularExpression pattern(
        QStringLiteral(R"(\A(?:CoolingSystem|LCT21001|LCT22002)[\w .:/()-]*\d+\.\d+[\w.()-]*\z)"),
        QRegularExpression::CaseInsensitiveOption);
    return pattern.match(text).hasMatch() ? text : QString{};
}

} // namespace ktc::lct
