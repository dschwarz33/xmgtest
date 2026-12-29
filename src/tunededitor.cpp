#include "tunededitor.hpp"
#include "language.hpp"

#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QtConcurrentRun>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>

namespace ktc::tuned {
namespace {
QString filename() {
    const auto dir=QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    return QDir::isAbsolutePath(dir)?dir+"/KeyTempControl/tuned-drafts.json":QString{};
}
QString invalid() {return ui::tr("Entwürfe nicht lesbar oder ungültig.","Cannot read drafts or invalid draft data.");}
QJsonObject encode(const Draft &d) {
    return {{"name",d.name},{"base",d.base},{"governor",d.governor},{"epp",d.epp},{"boost",d.boost}};
}
}

QByteArray render(const Draft &d) {
    if (!identifier(d.name) || !identifier(d.base) || d.name==d.base ||
        (!d.governor.isEmpty() && d.governor!="performance" && d.governor!="powersave") ||
        (!d.epp.isEmpty() && d.epp!="performance" && d.epp!="balance_performance" &&
         d.epp!="balance_power" && d.epp!="power") ||
        (!d.boost.isEmpty() && d.boost!="0" && d.boost!="1")) return {};
    QString output="[main]\nsummary=XMG Thermik "+d.name+"\ninclude="+d.base+"\n";
    if (!d.governor.isEmpty() || !d.epp.isEmpty() || !d.boost.isEmpty()) output+="\n[cpu]\n";
    if (!d.governor.isEmpty()) output+="governor="+d.governor+"\n";
    if (!d.epp.isEmpty()) output+="energy_performance_preference="+d.epp+"\n";
    if (!d.boost.isEmpty()) output+="boost="+d.boost+"\n";
    return output.toUtf8();
}
Drafts load(QString &error) {
    error=invalid();
    const auto path=filename();
    if (path.isEmpty()) return {};
    const QFileInfo info(path);
    if (!info.exists() && !info.isSymLink()) {error.clear();return {};}
    const auto obj=QJsonDocument::fromJson(readFile(path,true)).object();
    const auto rows=obj.value("drafts");
    if (obj.size()!=2 || obj["version"]!=schema || !rows.isArray() || rows.toArray().size()>maxDrafts) return {};
    Drafts drafts;
    for (const auto &row:rows.toArray()) {
        const auto data=row.toObject();
        Draft d{data["name"].toString(),data["base"].toString(),data["governor"].toString(),
                data["epp"].toString(),data["boost"].toString()};
        if (render(d).isEmpty() || encode(d)!=data || drafts.contains(d.name)) return {};
        drafts.insert(d.name,d);
    }
    error.clear();
    return drafts;
}
QString save(const Drafts &expected,const Drafts &updated) {
    if (updated.size()>maxDrafts) return ui::tr("Zu viele Entwürfe.","Too many drafts.");
    QJsonArray rows;
    for (auto it=updated.cbegin();it!=updated.cend();++it) {
        if (it.key()!=it->name || render(*it).isEmpty()) return invalid();
        rows.append(encode(*it));
    }
    const auto data=QJsonDocument(QJsonObject{{"version",schema},{"drafts",rows}}).toJson(QJsonDocument::Compact);
    const auto path=filename();
    const QFileInfo dir(QFileInfo(path).absolutePath());
    if (path.isEmpty() || dir.isSymLink() || !QDir().mkpath(dir.filePath())) return invalid();
    QLockFile lock(path+".lock");
    if (!lock.tryLock(0)) return ui::tr("Entwürfe in Bearbeitung.","Drafts busy.");
    QString error;
    if (load(error)!=expected || !error.isEmpty()) return ui::tr("Entwürfe extern geändert oder ungültig. Bitte neu öffnen.","Drafts changed externally or invalid. Reopen the application.");
    if (expected==updated) return {};
    QSaveFile file(path);
    if (data.size()>maxBytes || !file.open(QIODevice::WriteOnly) ||
        !file.setPermissions(QFile::ReadOwner|QFile::WriteOwner) || file.write(data)!=data.size() || !file.commit())
        return ui::tr("Speichern fehlgeschlagen.","Save failed.");
    return {};
}
QString exportNew(const QString &folder,const Draft &draft) {
    const auto data=render(draft);
    if (data.isEmpty() || !QDir::isAbsolutePath(folder)) return invalid();
    // This is a local export only, never an installation into a system profile.
    const auto destination=QFileInfo(folder).canonicalFilePath();
    if (destination.isEmpty() || destination=="/etc" || destination.startsWith("/etc/") ||
        destination=="/usr" || destination.startsWith("/usr/"))
        return ui::tr("Bitte einen lokalen Zielordner wählen.","Choose a local destination folder.");
    QFile file(QDir(destination).filePath("tuned.conf"));
    if (!file.open(QIODevice::WriteOnly|QIODevice::NewOnly))
        return ui::tr("Keine neue tuned.conf angelegt. ","Could not create tuned.conf. ")+file.errorString();
    if (file.write(data)!=data.size() || !file.flush())
        return ui::tr("Export unvollständig. Datei nicht verwenden.","Incomplete export. Do not use this file.");
    file.close();
    if (file.error()!=QFileDevice::NoError) return file.errorString();
    return {};
}
}

namespace ktc {
namespace {
struct EditorData {
    tuned::Snapshot snapshot;
    tuned::Drafts drafts;
    QString error;
};
QLabel *plain(const QString &text={}) {
    auto *line=new QLabel(text);
    line->setTextFormat(Qt::PlainText);
    line->setWordWrap(true);
    line->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return line;
}
}

TunedEditor::TunedEditor(QWidget *parent,QString inspectionRoot):QWidget(parent),inspectionRoot_(std::move(inspectionRoot)) {
    auto *page=new QVBoxLayout(this);
    auto *heading=new QHBoxLayout;
    heading->addWidget(active_=plain(),1);
    active_->setObjectName("notice");
    heading->addWidget(refresh_=new QPushButton(ui::tr("Zuordnung aktualisieren","Refresh mapping")));
    connect(refresh_,&QPushButton::clicked,this,&TunedEditor::inspect);
    page->addLayout(heading);
    page->addWidget(mapping_=plain());
    page->addWidget(plain(ui::tr("Die letzte Eingabe wird lokal gemerkt. Benannte Entwürfe kannst du in die Sammlung übernehmen. TuneD und das aktive Fedora-Profil bleiben unverändert.",
                                "The last edit is remembered locally. Add named drafts to your collection. TuneD and the current Fedora profile remain unchanged.")));
    auto *columns=new QHBoxLayout;
    auto *form=new QFormLayout;
    auto *chooser=new QHBoxLayout;
    names_=new QComboBox;
    names_->setObjectName("tunedDrafts");
    chooser->addWidget(names_,1);
    chooser->addWidget(remove_=new QPushButton(ui::tr("Löschen","Delete")));
    form->addRow(ui::tr("Entwürfe","Drafts"),chooser);
    name_=new QLineEdit;
    name_->setObjectName("tunedName");
    name_->setMaxLength(tuned::maxName);
    name_->setPlaceholderText("xmg-balanced");
    form->addRow(ui::tr("Profilname","Profile name"),name_);
    auto choice=[&](const QString &title,const char *id) {
        auto *box=new QComboBox;
        box->setObjectName(id);
        form->addRow(title,box);
        return box;
    };
    base_=choice(ui::tr("Fedora-Basis","Fedora base"),"tunedBase");
    governor_=choice("Governor","tunedGovernor");
    epp_=choice("CPU EPP","tunedEpp");
    boost_=choice("CPU Boost","tunedBoost");
    for (auto *box:{governor_,epp_,boost_}) box->addItem(ui::tr("Erben","Inherit"),QString{});
    for (const char *id:{"powersave","performance"}) governor_->addItem(id,id);
    for (const char *id:{"performance","balance_performance","balance_power","power"}) epp_->addItem(id,id);
    boost_->addItem(ui::tr("Ein","On"),"1");
    boost_->addItem(ui::tr("Aus","Off"),"0");
    columns->addLayout(form,1);
    preview_=new QPlainTextEdit;
    preview_->setReadOnly(true);
    preview_->setAccessibleName(ui::tr("Vorschau tuned.conf","tuned.conf preview"));
    columns->addWidget(preview_,1);
    page->addLayout(columns);
    page->addWidget(defaults_=plain());
    auto *actions=new QHBoxLayout;
    actions->addWidget(save_=new QPushButton(ui::tr("In Sammlung übernehmen","Add or update draft")));
    save_->setObjectName("tunedSave");
    actions->addWidget(export_=new QPushButton(ui::tr("Neue tuned.conf exportieren …","Export new tuned.conf …")));
    actions->addStretch();
    page->addLayout(actions);
    page->addWidget(status_=plain());
    page->addStretch();
    connect(save_,&QPushButton::clicked,this,[this]{persist(false);});
    connect(remove_,&QPushButton::clicked,this,[this]{persist(true);});
    connect(export_,&QPushButton::clicked,this,&TunedEditor::exportFile);
    connect(names_,&QComboBox::currentIndexChanged,this,&TunedEditor::select);
    const auto changed=[this]{updatePreview();memo_.changed();};
    connect(name_,&QLineEdit::textChanged,this,changed);
    for (auto *box:{base_,governor_,epp_,boost_})
        connect(box,&QComboBox::currentIndexChanged,this,changed);
    updateMapping();
    updatePreview();
}
TunedEditor::~TunedEditor() {memo_.flush();}
QString TunedEditor::basis(const QString &base) const {
    QJsonArray rows;
    for (const auto &entry:drafts_) rows.append(tuned::encode(entry));
    const auto options=snapshot_.effective.value(base);
    QJsonObject effective;
    for (auto it=options.cbegin();it!=options.cend();++it) effective.insert(it.key(),it.value());
    return detail::basisId({rows,base,QJsonArray::fromStringList(snapshot_.lineage.value(base)),effective});
}
QJsonObject TunedEditor::formData() const {
    const auto current=draft();
    return {{"basis",basis(current.base)},{"selected",names_->currentData().toString()},
            {"form",tuned::encode(current)}};
}
void TunedEditor::restoreForm() {
    const auto buffer=memo_.read();
    if (!buffer["selected"].isString()) return;
    const auto selected=names_->findData(buffer["selected"].toString());
    const auto fields=buffer["form"].toObject();
    const tuned::Draft value{fields["name"].toString(),fields["base"].toString(),fields["governor"].toString(),
                             fields["epp"].toString(),fields["boost"].toString()};
    if (selected<0 || fields!=tuned::encode(value) || value.name.size()>tuned::maxName ||
        !snapshot_.defaults.contains(value.base) || governor_->findData(value.governor)<0 ||
        epp_->findData(value.epp)<0 || boost_->findData(value.boost)<0 || buffer["basis"]!=basis(value.base)) return;
    const QSignalBlocker block(names_);
    names_->setCurrentIndex(selected);
    fill(value);
}
void TunedEditor::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (!loaded_) inspect();
}
void TunedEditor::setProfile(const QString &profile) {
    if (profile_==profile) return;
    profile_=profile;
    updateMapping();
}
void TunedEditor::inspect() {
    if (reading_ || exporting_) return;
    memo_.flush();
    reading_=true;
    updatePreview();
    status_->setText(ui::tr("Lese TuneD-Zuordnung …","Reading TuneD mapping …"));
    auto *job=new QFutureWatcher<EditorData>(this);
    connect(job,&QFutureWatcherBase::finished,this,[this,job] {
        auto result=job->future().takeResult();
        job->deleteLater();
        const auto prior=base_->currentText();
        snapshot_=std::move(result.snapshot);
        {
            const QSignalBlocker block(base_);
            base_->clear();
            base_->addItems(snapshot_.defaults.keys());
            base_->setCurrentIndex(base_->findText(loaded_?prior:"balanced"));
        }
        updateMapping();
        if (!loaded_) {
            drafts_=std::move(result.drafts);
            storageOk_=result.error.isEmpty();
            populate({});
            if (storageOk_) {
                restoreForm();
                memo_.bind([this]{return formData();},[this] {
                    status_->setText(ui::tr("Lokaler Entwurf konnte nicht gespeichert werden.","Could not save local draft."));
                });
            }
        }
        loaded_=true;
        reading_=false;
        status_->setText(storageOk_?QString{}:ui::tr("Entwürfe ungültig. Speichern gesperrt.","Invalid drafts. Saving disabled."));
        updatePreview();
    });
    job->setFuture(QtConcurrent::run([first=!loaded_,root=inspectionRoot_] {
        EditorData result;
        result.snapshot=tuned::inspect(root);
        if (first) result.drafts=tuned::load(result.error);
        return result;
    }));
}
void TunedEditor::updateMapping() {
    const auto unknown=ui::tr("unbekannt","unknown");
    active_->setText(ui::tr("Fedora aktuell   %1     ·     TuneD bei letzter Abfrage   %2",
                            "Current Fedora profile   %1     ·     TuneD at last refresh   %2")
                     .arg(profile_.isEmpty()?unknown:profile_,snapshot_.active.isEmpty()?unknown:snapshot_.active));
    QStringList pairs;
    for (const QString id:{"balanced","performance","power-saver"}) {
        const auto ac=snapshot_.ac.value(id,unknown);
        const auto battery=snapshot_.battery.value(id,unknown);
        const auto suffix=ac==battery ? QString{}:ui::tr(" (Akku %1)"," (battery %1)").arg(battery);
        pairs<<id+" → "+ac+suffix;
    }
    mapping_->setText(pairs.join("     ·     "));
}
tuned::Draft TunedEditor::draft() const {
    return {name_->text(),base_->currentText(),governor_->currentData().toString(),
            epp_->currentData().toString(),boost_->currentData().toString()};
}
void TunedEditor::populate(const QString &selected) {
    const QSignalBlocker block(names_);
    names_->clear();
    names_->addItem(ui::tr("Neuer Entwurf","New draft"),QString{});
    for (const auto &key:drafts_.keys()) names_->addItem(key,key);
    names_->setCurrentIndex(names_->findData(selected));
    select();
}
void TunedEditor::select() {
    memo_.reset();
    auto selected=drafts_.value(names_->currentData().toString());
    if (selected.name.isEmpty()) selected.base="balanced";
    fill(selected);
}
void TunedEditor::fill(const tuned::Draft &selected) {
    const QSignalBlocker a(name_),b(base_),c(governor_),d(epp_),e(boost_);
    name_->setText(selected.name);
    base_->setCurrentIndex(base_->findText(selected.base));
    governor_->setCurrentIndex(governor_->findData(selected.governor));
    epp_->setCurrentIndex(epp_->findData(selected.epp));
    boost_->setCurrentIndex(boost_->findData(selected.boost));
    updatePreview();
}
void TunedEditor::updatePreview() {
    const auto current=draft();
    if (!reading_ && !exporting_ && storageOk_) status_->clear();
    const auto bytes=tuned::render(current);
    const bool freshName=!drafts_.contains(current.name) || names_->currentData().toString()==current.name;
    const bool valid=!bytes.isEmpty() && snapshot_.defaults.contains(current.base) &&
                     !snapshot_.defaults.contains(current.name) && freshName;
    const bool free=loaded_ && !reading_ && !exporting_;
    refresh_->setEnabled(!reading_ && !exporting_);
    for (auto *box:{names_,base_,governor_,epp_,boost_}) box->setEnabled(free);
    name_->setEnabled(free);
    remove_->setEnabled(free && storageOk_ && names_->currentIndex()>0 && names_->currentData().toString()==current.name);
    save_->setEnabled(free && valid && storageOk_);
    export_->setEnabled(free && valid);
    const auto info=snapshot_.defaults.value(current.base);
    defaults_->setText(info.isEmpty()?ui::tr("Keine lesbare Basis ausgewählt.","No readable base selected."):
        ui::tr("Vorgaben der Basis   ·   ","Base defaults   ·   ")+info);
    preview_->setPlainText(valid?QString::fromUtf8(bytes):
        ui::tr("Basis auswählen und eigenen Namen aus a–z, 0–9, _ oder - eingeben. Bestehende Entwürfe oben auswählen.",
               "Choose a base and a unique name using a–z, 0–9, _ or -. Select existing drafts above."));
}
void TunedEditor::persist(bool remove) {
    if (reading_ || exporting_ || !(remove?remove_:save_)->isEnabled()) return;
    auto next=drafts_;
    const auto current=draft();
    if (remove) next.remove(current.name);
    else next[current.name]=current;
    const auto error=tuned::save(drafts_,next);
    if (!error.isEmpty()) {status_->setText(error);return;}
    drafts_=std::move(next);
    populate(remove?QString{}:current.name);
    status_->setText(remove?ui::tr("Entwurf gelöscht.","Draft deleted."):ui::tr("Lokal gespeichert.","Saved locally."));
}
void TunedEditor::exportFile() {
    if (reading_ || exporting_ || !export_->isEnabled()) return;
    exporting_=true;
    const auto current=draft();
    updatePreview();
    QPointer<TunedEditor> self(this);
    auto *dialog=new QFileDialog(this,ui::tr("Zielordner für neue tuned.conf","Folder for new tuned.conf"),QDir::homePath());
    dialog->setFileMode(QFileDialog::Directory);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog,&QFileDialog::finished,this,[this,dialog,current,self](int result) {
        if (!self || !exporting_) return;
        QString message;
        if (result==QDialog::Accepted && current==draft()) {
            const auto error=tuned::exportNew(dialog->selectedFiles().value(0),current);
            message=error.isEmpty()?ui::tr("Exportiert. Keine Systemänderung.","Exported. No system change."):error;
        }
        exporting_=false;
        updatePreview();
        if (!message.isEmpty()) status_->setText(message);
    });
    dialog->open();
}
}
