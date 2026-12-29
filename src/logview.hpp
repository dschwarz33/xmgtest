#pragma once

#include <QJsonObject>
#include <QList>
#include <QStringList>
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;

namespace ktc {
namespace log_view {
// Retain the existing viewer budget, measured in single-line entries.
inline constexpr int entryLimit=180;
// Minimum text viewport height in pixels inherited from the incident panel.
inline constexpr int minimumHeightPx=68;
// Maximum characters per untrusted message and journal excerpt, as in the old viewer.
inline constexpr int excerptChars=320;
// A source tag is a short provider identifier, not a second raw message.
inline constexpr int sourceChars=48;
// Bound the literal search term, in characters, to the visible excerpt size.
inline constexpr int queryChars=excerptChars;
}

// A private value per live view or replay worker. Never retains complete samples.
class LogBuffer final {
public:
    enum class Topic { All, Nvidia, Energy, Amd, Fedora, Marker };
    void appendSample(const QJsonObject &sample);
    void appendMessage(const QString &text,bool marker=false);
    [[nodiscard]] QStringList matching(Topic topic,const QString &query) const;
    [[nodiscard]] qsizetype size() const { return entries_.size(); }
private:
    struct Entry {
        QString line;
        bool nvidia=false,energy=false,amd=false,fedora=false,marker=false;
        [[nodiscard]] bool matches(Topic topic) const;
    };
    QList<Entry> entries_;
    void append(Entry entry);
};

// All widgets belong to the GUI thread. Data comes exclusively from the existing
// asynchronous telemetry stream or a validated replay, never a second journal.
class LogView final : public QWidget {
public:
    explicit LogView(QWidget *parent=nullptr);
    void appendSample(const QJsonObject &sample);
    void appendMessage(const QString &text,bool marker=false);
    void replace(LogBuffer entries);
protected:
    void showEvent(QShowEvent *event) override;
private:
    QComboBox *topic_;
    QLineEdit *search_;
    QLabel *count_;
    QPlainTextEdit *text_;
    LogBuffer entries_;
    QStringList displayed_;
    bool deferred_=false;
    void refresh();
};
}
