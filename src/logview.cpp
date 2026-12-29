#include "view_choices.hpp"
#include "logview.hpp"
#include "language.hpp"
#include "telemetry.hpp"

#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace ktc {
namespace {
using namespace log_view;
QString excerpt(const QString &text,int limit=excerptChars) {
    QString result=text.left(limit).simplified();
    // A binary kernel field must not insert invisible controls or more blocks.
    for (auto &ch:result)
        if (!ch.isPrint() && !ch.isSurrogate()) ch=QChar::ReplacementCharacter;
    if (text.size()>limit) result+=u'…';
    return result;
}
QString localTime(const QDateTime &time) {
    return time.isValid()?time.toString("HH:mm:ss.zzz"):ui::tr("k. A.","n/a");
}
}

bool LogBuffer::Entry::matches(Topic topic) const {
    switch (topic) {
    case Topic::All: return true;
    case Topic::Nvidia: return nvidia;
    case Topic::Energy: return energy;
    case Topic::Amd: return amd;
    case Topic::Fedora: return fedora;
    case Topic::Marker: return marker;
    }
    return false;
}

void LogBuffer::append(Entry entry) {
    if (entries_.size()>=entryLimit) entries_.removeFirst();
    entries_.append(std::move(entry));
}

void LogBuffer::appendSample(const QJsonObject &sample) {
    const auto events=sample.value("events").toArray();
    if (events.isEmpty()) return;
    const auto date=QDateTime::fromString(sample.value("time").toString(),Qt::ISODateWithMs).toLocalTime();
    const auto stamp=sample.value("mono_us").toInteger(-1);
    for (const auto &value:events) {
        const auto event=value.toObject();
        const auto source=excerpt(event.value("source").toString(),sourceChars);
        const auto field=event.value("field").toString();
        const auto kind=event.value("kind").toString();
        const auto raw=excerpt(event.value("raw").toString());
        const auto when=event.value("mono_us").toInteger(-1);
        const auto time=when>=0 && stamp>=0?date.addMSecs((when-stamp)/usPerMs):QDateTime{};
        Entry entry;
        entry.line=localTime(time)+"   ["+source+"]   "+excerpt(event.value("message").toString());
        if (!raw.isEmpty()) entry.line+="   "+raw;
        if (event.value("truncated").toBool()) entry.line+=ui::tr("   [gekürzt]","   [truncated]");
        entry.marker=kind=="marker";
        entry.fedora=source=="journal" || kind.startsWith("kernel_");
        // Categories can overlap. A GPU power cap belongs to both its provider
        // and energy. Generic GPU resets alone do not identify a GPU vendor.
        const QString kernel=entry.fedora?raw.toLower():QString{};
        entry.nvidia=source=="NVML" || source.startsWith("nvidia",Qt::CaseInsensitive) ||
                     kernel.contains("nvidia") || kernel.contains("nvrm:") || kernel.contains("nouveau");
        entry.amd=source.startsWith("amd",Qt::CaseInsensitive) || field.startsWith("amd_") ||
                  kernel.contains("amd") || kernel.contains("k10temp");
        entry.energy=kind.startsWith("energy_") || kind=="power" || kind=="current" || kind=="external" || kind=="power_supply" ||
                     kind=="profile" || kind=="kernel_acpi" || kind=="kernel_thermal" ||
                     source=="PowerProfiles" || source=="power_supply" || source=="cpufreq" ||
                     kernel.contains("power") || kernel.contains("battery") || kernel.contains("pstate");
        append(std::move(entry));
    }
}

void LogBuffer::appendMessage(const QString &text,bool marker) {
    Entry entry;
    entry.line=localTime(QDateTime::currentDateTime())+"   [XMG Thermik]   "+excerpt(text);
    entry.marker=marker;
    append(std::move(entry));
}

QStringList LogBuffer::matching(Topic topic,const QString &query) const {
    QStringList result;
    for (const auto &entry:entries_)
        if (entry.matches(topic) && (query.isEmpty() || entry.line.contains(query,Qt::CaseInsensitive)))
            result.append(entry.line);
    return result;
}

LogView::LogView(QWidget *parent):QWidget(parent) {
    auto *layout=new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    auto *filters=new QHBoxLayout;
    filters->addWidget(new QLabel(ui::tr("Protokoll","Log")));
    topic_=new QComboBox;
    topic_->setObjectName("logTopic");
    topic_->setAccessibleName(ui::tr("Protokollquelle","Log source"));
    using Topic=LogBuffer::Topic;
    topic_->addItem(ui::tr("Alle Meldungen","All messages"),int(Topic::All));
    topic_->addItem("NVIDIA",int(Topic::Nvidia));
    topic_->addItem(ui::tr("Energie","Energy"),int(Topic::Energy));
    topic_->addItem("AMD",int(Topic::Amd));
    topic_->addItem(ui::tr("Fedora (Kernel)","Fedora (kernel)"),int(Topic::Fedora));
    topic_->addItem(ui::tr("Markierungen","Markers"),int(Topic::Marker));
    filters->addWidget(topic_);
    ui::ViewChoice::remember(topic_,"log-topic");
    search_=new QLineEdit;
    search_->setObjectName("logSearch");
    search_->setClearButtonEnabled(true);
    search_->setMaxLength(queryChars);
    search_->setPlaceholderText(ui::tr("Meldungen durchsuchen","Search messages"));
    filters->addWidget(search_,1);
    count_=new QLabel;
    count_->setMinimumWidth(count_->fontMetrics().horizontalAdvance(
        ui::tr("%1 von %2","%1 of %2").arg(entryLimit).arg(entryLimit)));
    filters->addWidget(count_);
    layout->addLayout(filters);
    text_=new QPlainTextEdit;
    text_->setReadOnly(true);
    text_->setMaximumBlockCount(entryLimit);
    text_->setMinimumHeight(minimumHeightPx);
    text_->setPlaceholderText(ui::tr("Keine passenden Meldungen in dieser Sitzung.","No matching messages in this session."));
    text_->setToolTip(ui::tr("Die letzten %1 Messereignisse und Kernelmeldungen der Sitzung. Nur im RAM.","Latest %1 measurement events and kernel messages from this session. Memory only.").arg(entryLimit));
    text_->setStyleSheet("background:#152935; border:1px solid #2a4351; border-radius:7px; padding:4px;");
    layout->addWidget(text_);
    connect(topic_,&QComboBox::currentIndexChanged,this,&LogView::refresh);
    connect(search_,&QLineEdit::textChanged,this,&LogView::refresh);
    refresh();
}

void LogView::appendSample(const QJsonObject &sample) {
    if (sample.value("events").toArray().isEmpty()) return;
    entries_.appendSample(sample);
    // Preserve the entire bounded history in the tray without laying out text.
    if (!isVisible() || window()->isMinimized()) deferred_=true;
    else refresh();
}
void LogView::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (deferred_) refresh();
}
void LogView::appendMessage(const QString &text,bool marker) {
    entries_.appendMessage(text,marker);
    refresh();
}
void LogView::replace(LogBuffer entries) {
    entries_=std::move(entries);
    refresh();
}
void LogView::refresh() {
    deferred_=false;
    const auto lines=entries_.matching(LogBuffer::Topic(topic_->currentData().toInt()),search_->text().trimmed());
    count_->setText(ui::tr("%1 von %2","%1 of %2").arg(lines.size()).arg(entries_.size()));
    if (lines==displayed_) return;
    auto *scroll=text_->verticalScrollBar();
    const int previous=scroll->value();
    const bool follow=previous==scroll->maximum();
    // Normal additions keep the user's selection. Rebuild only after a filter
    // change, replay replacement or eviction that changed the visible prefix.
    const auto previousCount=displayed_.size();
    const bool extending=lines.size()>previousCount && previousCount>0 &&
        std::equal(displayed_.cbegin(),displayed_.cend(),lines.cbegin());
    displayed_=lines;
    if (extending) text_->appendPlainText(lines.mid(previousCount).join('\n'));
    else text_->setPlainText(lines.join('\n'));
    scroll->setValue(follow?scroll->maximum():previous);
}
}
