#include "energyeditor.hpp"
#include "energyobserver.hpp"
#include "profiles.hpp"
#include "control.hpp"
#include "language.hpp"
#include "quality.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QtConcurrentRun>

namespace ktc {
namespace {
QString rulesId(const apps::Rules &rules) {
    QJsonArray rows;
    for (const auto &rule:rules)
        rows.append(QJsonArray{rule.title,rule.executable,rule.ac,rule.battery,rule.automatic,
                               rule.cooling?curve::toJson(*rule.cooling):QJsonObject{}});
    return detail::basisId(rows);
}
QComboBox *powerChoice() {
    auto *result=new QComboBox;
    result->addItem(ui::tr("Aktuelles Profil beibehalten","Keep current profile"),QString{});
    result->addItem(ui::tr("Leistung","Performance"),"performance");
    result->addItem(ui::tr("Energiesparen","Power saver"),"power-saver");
    return result;
}
}

EnergyEditor::EnergyEditor(QWidget *parent):QWidget(parent) {
    auto *outer=new QVBoxLayout(this);
    auto *box=new QFrame;
    box->setObjectName("box");
    outer->addWidget(box);
    auto *body=new QVBoxLayout(box);
    body->addWidget(text(ui::tr("Anwendungsprofile","Application profiles"),"heading"));
    body->addWidget(text(ui::tr("Fedora hält das Profil vorübergehend. Nach dem Ende übernimmt wieder die Systemauswahl. "
                                "EPP und Boost folgen Fedora. Die Lüfter werden nur bei eigener Freigabe übernommen.",
                                "Fedora holds the profile temporarily. The system selection takes over afterwards. "
                                "Fedora controls EPP and boost. Fan control requires a separate opt-in.")));
    body->addWidget(form_=new QWidget);
    auto *editor=new QVBoxLayout(form_);
    editor->setContentsMargins(0,0,0,0);
    auto *bar=new QHBoxLayout;
    bar->addWidget(names_=new QComboBox,1);
    names_->setAccessibleName(ui::tr("Profil wählen","Choose profile"));
    auto *newRule=new QPushButton(ui::tr("Neu","New"));
    auto *game=new QPushButton(ui::tr("Vorlage für PoE 2","PoE 2 template"));
    bar->addWidget(newRule);
    bar->addWidget(game);
    editor->addLayout(bar);
    auto *fields=new QFormLayout;
    editor->addLayout(fields);
    fields->addRow(ui::tr("Profilname","Profile name"),title_=new QLineEdit);
    title_->setMaxLength(apps::maxTitle);
    fields->addRow(ui::tr("Programmdatei","Executable"),executable_=new QLineEdit);
    executable_->setPlaceholderText(ui::tr("Exakter Dateiname ohne Pfad","Exact filename without path"));
    executable_->setMaxLength(apps::maxExecutable);
    auto *power=new QHBoxLayout;
    power->addWidget(ac_=powerChoice(),1);
    power->addWidget(text(ui::tr("Akku","Battery")));
    power->addWidget(battery_=powerChoice(),1);
    fields->addRow(ui::tr("Netzbetrieb","AC power"),power);
    battery_->setAccessibleName(ui::tr("Fedora bei Akkubetrieb","Fedora on battery"));
    ac_->setAccessibleName(ui::tr("Fedora im Netzbetrieb","Fedora on AC power"));
    editor->addWidget(automaticBox_=new QCheckBox(ui::tr("Nach Aufnahme in die Liste automatisch verwenden, solange die Anwendung läuft",
                                                        "After adding to the list, apply automatically while the application runs")));
    auto *cool=new QHBoxLayout;
    cool->addWidget(fans_=new QCheckBox(ui::tr("Programm darf Lüfter übernehmen","Allow application fan control")));
    cool->addWidget(layout_=new QComboBox);
    layout_->addItem(ui::tr("Spielen","Gaming"),"gaming");
    layout_->addItem(ui::tr("Früh kühlen","Cool early"),"early");
    layout_->addItem(ui::tr("Leise","Quiet"),"quiet");
    cool->addWidget(predictive_=new QCheckBox(ui::tr("Vorausschauend","Predictive")));
    cool->addStretch();
    editor->addLayout(cool);
    editor->addWidget(points_=new QWidget);
    grid_=new QGridLayout(points_);
    grid_->setContentsMargins(0,0,0,0);
    for (size_t i=0;i<degrees_.size();++i) {
        const auto col=int(i+1);
        grid_->addWidget(degrees_[i]=text({}),0,col);
        for (size_t channel=0;channel<values_.size();++channel) {
            const auto row=int(channel+1);
            if (!i) grid_->addWidget(text(ui::tr("Lüfter %1","Fan %1").arg(row)),row,0);
            auto *field=values_[channel][i]=new QSpinBox;
            field->setSuffix(" %");
            field->setButtonSymbols(QAbstractSpinBox::NoButtons);
            grid_->addWidget(field,row,col);
        }
    }
    editor->addWidget(text(ui::tr("Die letzte Eingabe bleibt als Entwurf erhalten. Nur übernommene Profile gelten für die Automatik.",
                                  "The last edit is kept as a draft. Only profiles in the list can run automatically.")));
    auto *buttons=new QHBoxLayout;
    buttons->addWidget(save_=new QPushButton(ui::tr("In Liste übernehmen","Add or update profile")));
    buttons->addWidget(remove_=new QPushButton(ui::tr("Löschen","Delete")));
    buttons->addStretch();
    buttons->addWidget(run_=new QPushButton(ui::tr("Jetzt bis zum Stopp anwenden","Apply now until stopped")));
    editor->addLayout(buttons);
    auto *status=new QHBoxLayout;
    status->addWidget(summary_=text({},"notice"),1);
    status->addWidget(release_=new QPushButton(ui::tr("Profil beenden","Stop profile")));
    body->addLayout(status);
    names_->setObjectName("applicationProfiles");
    title_->setObjectName("applicationTitle");
    executable_->setObjectName("applicationExecutable");
    ac_->setObjectName("applicationAc");
    automaticBox_->setObjectName("applicationAuto");
    fans_->setObjectName("applicationFans");
    layout_->setObjectName("applicationLayout");
    save_->setObjectName("applicationSave");
    run_->setObjectName("startApplicationProfile");
    release_->setObjectName("stopApplicationProfile");
    body->addWidget(note_=text({}));
    body->addWidget(text(ui::tr("Nur eigene Prozesse. Bei mehreren Treffern gilt zuerst die oberste Regel. "
                                "Ein manueller Stopp sperrt die Regel bis zum nächsten Anwendungsstart. "
                                "Beim Wechsel der Stromquelle endet ein manuell gestartetes Profil.",
                                "Only your own processes are detected. The first match wins. "
                                "A manual stop blocks the rule until the application restarts. "
                                "Changing the power source ends a manually started profile.")));
    outer->addStretch();
    connect(names_,&QComboBox::currentIndexChanged,this,&EnergyEditor::load);
    connect(newRule,&QPushButton::clicked,this,[this]{populate(-1);});
    connect(game,&QPushButton::clicked,this,[this]{
        populate(-1);
        title_->setText("PoE 2");
        executable_->setText("PathOfExileSteam.exe");
        ac_->setCurrentIndex(ac_->findData("performance"));
        layout_->setCurrentIndex(layout_->findData("early"));
    });
    connect(fans_,&QCheckBox::toggled,this,[this](bool enabled){
        points_->setVisible(enabled);
        layout_->setEnabled(enabled);
        predictive_->setEnabled(enabled);
    });
    connect(layout_,&QComboBox::currentIndexChanged,this,[this]{
        const auto id=layout_->currentData().toString();
        fill(id=="quiet"?curve::quiet():id=="early"?curve::early():curve::gaming());
    });
    connect(save_,&QPushButton::clicked,this,[this]{edit(false);});
    connect(remove_,&QPushButton::clicked,this,[this]{edit(true);});
    connect(run_,&QPushButton::clicked,this,[this]{begin(draft(),false,sample_clock::bootMs());});
    connect(release_,&QPushButton::clicked,this,[this]{end(ui::tr("Profil gestoppt.","Profile stopped."));});
    connect(&timer_,&QTimer::timeout,this,&EnergyEditor::poll);
    timer_.setInterval(apps::scanPeriod);
    QString error;
    const auto saved=apps::load(error);
    if (saved) rules_=*saved;
    else note_->setText(error);
    populate(rules_.isEmpty()?-1:0);
    if (saved) {
        restoreForm();
        memo_.bind([this]{return formData();},[this] {
            note_->setText(ui::tr("Lokaler Entwurf konnte nicht gespeichert werden.","Could not save local draft."));
        });
        const auto changed=[this] {
            if (!loadingForm_ && state_!=State::Closed) memo_.changed();
        };
        for (auto *field:{title_,executable_}) connect(field,&QLineEdit::textChanged,this,changed);
        for (auto *selector:{ac_,battery_,layout_}) connect(selector,&QComboBox::currentIndexChanged,this,changed);
        for (auto *check:{automaticBox_,fans_,predictive_}) connect(check,&QCheckBox::toggled,this,changed);
        for (const auto &channel:values_)
            for (auto *spin:channel) connect(spin,&QSpinBox::valueChanged,this,changed);
    }
    updateUi();
}
EnergyEditor::~EnergyEditor() {memo_.flush();}
QJsonObject EnergyEditor::formData() const {
    // Keep individual points even while the user is correcting a falling
    // curve. The regular validator still gates both admission and activation.
    QJsonArray points;
    const auto layout=layout_->currentData().toString();
    const auto count=layout=="quiet"?curve::quietTemperatures.size():curve::temperatures.size();
    for (const auto &channel:values_)
        for (size_t i=0;i<count;++i) points.append(channel[i]->value());
    return {{"basis",rulesId(rules_)},{"row",names_->currentIndex()},
            {"title",title_->text()},{"executable",executable_->text()},
            {"ac",ac_->currentData().toString()},{"battery",battery_->currentData().toString()},
            {"automatic",automaticBox_->isChecked()},{"fans",fans_->isChecked()},
            {"predictive",predictive_->isChecked()},{"layout",layout},{"points",points}};
}
void EnergyEditor::restoreForm() {
    const auto buffer=memo_.read();
    if (buffer.isEmpty() || buffer["basis"]!=rulesId(rules_)) return;
    const int row=buffer["row"].toInt(-2);
    if (row<-1 || row>=rules_.size()) return;
    for (const auto *key:{"title","executable","ac","battery","layout"})
        if (!buffer[key].isString()) return;
    for (const auto *key:{"automatic","fans","predictive"})
        if (!buffer[key].isBool()) return;
    const auto title=buffer["title"].toString(),exe=buffer["executable"].toString();
    const auto ac=ac_->findData(buffer["ac"].toString()),battery=battery_->findData(buffer["battery"].toString());
    const auto layout=layout_->findData(buffer["layout"].toString());
    if (title.size()>apps::maxTitle || exe.size()>apps::maxExecutable || ac<0 || battery<0 || layout<0) return;
    curve::Curve c;
    if (buffer["layout"]=="quiet") c.layout=curve::Layout::Quiet;
    c.predictive=buffer["predictive"].toBool();
    const auto points=buffer["points"].toArray();
    const auto count=curve::anchors(c).size();
    if (points.size()!=qsizetype(values_.size()*count)) return;
    qsizetype cursor=0;
    for (auto *channel:{&c.fan1,&c.fan2}) {
        for (size_t i=0;i<count;++i) {
            const int value=points.at(cursor++).toInt(-1);
            if (value<curve::minimumAt(c,i) || value>curve::maxDuty) return;
            (*channel)[i]=value;
        }
    }
    // Never edit rules_, call begin() or grant a fan lease here.
    populate(row);
    title_->setText(title);
    executable_->setText(exe);
    automaticBox_->setChecked(buffer["automatic"].toBool());
    ac_->setCurrentIndex(ac);
    battery_->setCurrentIndex(battery);
    layout_->setCurrentIndex(layout);
    fill(c);
    fans_->setChecked(buffer["fans"].toBool());
    note_->setText(ui::tr("Lokaler Entwurf wiederhergestellt. Die Profilliste ist unverändert.",
                          "Local draft restored. The profile list is unchanged."));
}
void EnergyEditor::populate(int row) {
    const QSignalBlocker block(names_);
    names_->clear();
    for (const auto &rule:rules_) names_->addItem(rule.title);
    names_->setPlaceholderText(ui::tr("Neues Profil","New profile"));
    names_->setCurrentIndex(row);
    load(row);
}
void EnergyEditor::load(int row) {
    const QScopedValueRollback guard(loadingForm_,true);
    memo_.reset();
    const auto rule=rules_.value(row);
    title_->setText(rule.title);
    executable_->setText(rule.executable);
    automaticBox_->setChecked(rule.automatic);
    ac_->setCurrentIndex(ac_->findData(rule.ac));
    battery_->setCurrentIndex(battery_->findData(rule.battery));
    const auto c=rule.cooling.value_or(curve::gaming());
    auto early=curve::early();
    early.predictive=c.predictive;
    layout_->setCurrentIndex(layout_->findData(c.layout==curve::Layout::Quiet?"quiet":early==c?"early":"gaming"));
    fill(c);
    fans_->setChecked(rule.cooling.has_value());
    points_->setVisible(fans_->isChecked());
    layout_->setEnabled(fans_->isChecked());
    predictive_->setEnabled(fans_->isChecked());
    remove_->setEnabled(row>=0);
}
void EnergyEditor::fill(const curve::Curve &c) {
    predictive_->setChecked(c.predictive);
    const auto anchors=curve::anchors(c);
    for (size_t i=0;i<degrees_.size();++i) {
        const bool present=i<anchors.size();
        degrees_[i]->setVisible(present);
        if (present) degrees_[i]->setText(QString::number(anchors[i])+" °C");
        for (size_t channel=0;channel<values_.size();++channel) {
            auto *field=values_[channel][i];
            field->setVisible(present);
            if (!present) continue;
            field->setAccessibleName(ui::tr("Lüfter %1 bei %2 °C","Fan %1 at %2 °C").arg(channel+1).arg(anchors[i]));
            field->setRange(curve::minimumAt(c,i),curve::maxDuty);
            field->setValue((channel?c.fan2:c.fan1)[i]);
            field->setEnabled(field->minimum()!=field->maximum());
        }
    }
}
apps::Rule EnergyEditor::draft() const {
    apps::Rule rule{title_->text().trimmed(),executable_->text().trimmed(),ac_->currentData().toString(),
                    battery_->currentData().toString(),automaticBox_->isChecked(),{}};
    if (fans_->isChecked()) {
        curve::Curve c;
        if (layout_->currentData()=="quiet") c.layout=curve::Layout::Quiet;
        c.predictive=predictive_->isChecked();
        for (size_t i=0;i<curve::anchors(c).size();++i) {
            c.fan1[i]=values_[0][i]->value();
            c.fan2[i]=values_[1][i]->value();
        }
        rule.cooling=c;
    }
    return rule;
}
void EnergyEditor::edit(bool remove) {
    if (state_!=State::Idle) return;
    auto next=rules_;
    int row=names_->currentIndex();
    if (remove) {
        if (row<0 || row>=next.size()) return;
        next.removeAt(row);
        row=next.isEmpty()?-1:0;
    } else if (row<0) {
        row=int(next.size());
        next.append(draft());
    } else next[row]=draft();
    const auto error=apps::save(rules_,next);
    if (!error.isEmpty()) {note_->setText(error);return;}
    ++epoch_;
    rules_=next;
    populate(row);
    note_->setText(remove?ui::tr("Profil gelöscht.","Profile deleted."):ui::tr("Profil gespeichert.","Profile saved."));
    updateUi();
}

void EnergyEditor::bindRules(Control *control,Start start,Stop stop) {
    if (control_ || !control || state_!=State::Idle) return;
    control_=control;
    start_=std::move(start);
    stop_=std::move(stop);
    updateUi();
}
bool EnergyEditor::active() const {
    return state_==State::Starting || state_==State::Active || state_==State::Withdrawing || state_==State::Releasing;
}
bool EnergyEditor::manageModes(bool reserve) {
    if (state_!=State::Idle || managed_==reserve) return false;
    ++epoch_;
    managed_=reserve;
    updateUi();
    return true;
}
bool EnergyEditor::readyForMode() const {
    return managed_ && state_==State::Idle && control_ && !blocked_ && !control_->busy() &&
        isEnabled() && fresh_.remainingMs()>0 && !effective_.isEmpty() && !control_->profileOwner().isEmpty();
}
QString EnergyEditor::feedback() const {return note_->text();}
bool EnergyEditor::startMode(const QString &name,const QString &power,const std::optional<curve::Curve> &cooling) {
    if (!readyForMode() || (cooling && !curve::valid(*cooling))) return false;
    // PPD only offers temporary holds for performance and power-saver.
    // Never replace a different system-wide baseline behind the user's back.
    if (power=="balanced" && effective_!="balanced") {
        note_->setText(ui::tr("Bitte unter Energie zuerst das Fedora-Grundprofil Ausgeglichen auswählen.",
                              "Select Balanced as the Fedora baseline under Power first."));
        return false;
    }
    begin({name,{},power,power,false,cooling},false,sample_clock::bootMs());
    return active();
}
void EnergyEditor::stopMode() {
    if (managed_) end(ui::tr("Modus beendet.","Mode ended."),false);
}
bool EnergyEditor::hasAutomaticRule() const {
    return !managed_ && std::any_of(rules_.cbegin(),rules_.cend(),[](const auto &r){return r.automatic;});
}
bool EnergyEditor::automationReady() const {
    return state_==State::Idle && control_ && !blocked_ && isEnabled() &&
           fresh_.remainingMs()>0 && hasAutomaticRule();
}
void EnergyEditor::updateUi() {
    const bool idle=state_==State::Idle;
    const bool waiting=state_==State::Starting;
    const bool watching=hasAutomaticRule();
    if (control_) control_->reserveApplicationProfile(active() && !target_.isEmpty());
    form_->setEnabled(idle && !managed_);
    run_->setEnabled(idle && !managed_ && control_ && !blocked_);
    release_->setEnabled(waiting || state_==State::Active);
    release_->setText(waiting?ui::tr("Anfrage zurückziehen","Withdraw request"):ui::tr("Profil beenden","Stop profile"));
    if (idle) summary_->setText(watching?ui::tr("Automatik bereit","Automatic rules ready"):ui::tr("Automatik aus","Automatic rules off"));
    else if (waiting) summary_->setText(ui::tr("Fedora prüft das Profil …","Fedora is checking the profile …"));
    else if (state_==State::Withdrawing || state_==State::Releasing) summary_->setText(ui::tr("Rückgabe läuft …","Releasing …"));
    else if (state_==State::Active) summary_->setText(ui::tr("Aktiv · ","Active · ")+selected_.title);
    if (control_ && state_!=State::Closed && (watching || active())) {
        if (!timer_.isActive()) timer_.start();
    } else timer_.stop();
}

void EnergyEditor::observe(const QJsonObject &sample,bool blocked) {
    if (state_==State::Closed || !control_) return;
    fresh_.receive(sample);
    const auto power=sample["ac_online"];
    const auto oldPower=plugged_;
    plugged_=quality::usable(sample,"ac_online") && power.isBool() ? std::optional(power.toBool()) : std::nullopt;
    effective_=control_->updateProfile(sample);
    const auto provider=sample["energy"].toObject();
    if (sample.isEmpty() || provider.value("mono_us").toInteger()>observed_.value("mono_us").toInteger())
        observed_=provider;
    if (blocked_!=blocked) {blocked_=blocked;updateUi();}
    if (state_!=State::Active && state_!=State::Starting) return;
    if (blocked || !fresh_.remainingMs()) {
        end(ui::tr("Messung aktiv oder Daten veraltet.","Measurement active or data stale."));
        return;
    }
    if (selected_.ac!=selected_.battery && (!plugged_ || oldPower!=plugged_)) {
        end(ui::tr("Stromversorgung geändert oder unbekannt.","Power source changed or unknown."),false);
        return;
    }
    const auto &powerState=observed_;
    const auto owner=powerState["owner"].toString();
    if (!target_.isEmpty() && powerState["mono_us"].toInteger()>confirmedUs_ &&
        ((!owner.isEmpty() && owner!=requestedOwner_) || (lease_ && !apps::ownHold(powerState,lease_)))) {
        end(ui::tr("Dienst gewechselt oder temporäre Anforderung beendet.","Provider changed or temporary hold ended."));
        return;
    }
    const auto stamp=sample["quality"].toObject()["profile"].toObject()["mono_us"].toInteger();
    if (!target_.isEmpty() && state_==State::Active &&
        ((stamp>confirmedUs_ && effective_!=target_) || effective_.isEmpty()))
        end(ui::tr("Fedora-Profil extern geändert oder unbestätigt.","Fedora profile changed externally or unconfirmed."));
}
void EnergyEditor::poll() {
    if (active() && !fresh_.remainingMs())
        end(ui::tr("Messdaten abgelaufen.","Sensor readings expired."));
    if (managed_ || !isEnabled() || blocked_ || scanning_ || !control_ || state_==State::Closed || state_==State::Withdrawing || state_==State::Releasing ||
        !fresh_.remainingMs() || (active() && !automatic_)) return;
    QSet<QString> wanted;
    for (const auto &rule:std::as_const(rules_)) if (rule.automatic) wanted.insert(apps::key(rule.executable));
    if (wanted.isEmpty()) return;
    scanning_=true;
    const auto epoch=epoch_;
    auto *watcher=new QFutureWatcher<apps::Scan>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,epoch]{
        const auto result=watcher->result();
        watcher->deleteLater();
        scanning_=false;
        if (epoch==epoch_ && state_!=State::Closed && !blocked_) choose(result);
    });
    watcher->setFuture(QtConcurrent::run(apps::scan,std::move(wanted)));
}
void EnergyEditor::choose(const apps::Scan &result) {
    if (!result.current(sample_clock::bootMs())) {
        if (automatic_ && active()) end(ui::tr("Prozessliste nicht bestätigt.","Process list unavailable."));
        return;
    }
    suppressed_.intersect(result.found);
    if (active()) {
        if (!automatic_) return;
        if (result.found.contains(apps::key(selected_.executable))) misses_=0;
        else if (++misses_>=apps::missesToRelease) end(ui::tr("Anwendung beendet.","Application closed."),false);
        return;
    }
    const auto index=apps::choose(rules_,result.found,suppressed_);
    if (index>=0) begin(rules_.at(index),true,result.startedMs);
}
void EnergyEditor::begin(apps::Rule rule,bool automatic,qint64 startedMs) {
    if (!isEnabled() || !control_ || state_!=State::Idle || control_->busy() || blocked_ || !fresh_.remainingMs()) return;
    const bool baselineOnly=managed_ && rule.ac=="balanced" && rule.battery==rule.ac && rule.ac==effective_;
    const auto error=baselineOnly ? QString{} : apps::validate({rule});
    if (!error.isEmpty()) {note_->setText(error);return;}
    if (rule.ac!=rule.battery && !plugged_) {
        note_->setText(ui::tr("Stromversorgung unbekannt.","Power source unknown."));
        return;
    }
    target_=plugged_.value_or(false)?rule.ac:rule.battery;
    if (target_.isEmpty() && !rule.cooling) {
        note_->setText(ui::tr("Für diese Stromquelle ist keine Änderung gewählt.","No change selected for this power source."));
        return;
    }
    requestedOwner_=control_->profileOwner();
    if (!target_.isEmpty() && (effective_.isEmpty() || requestedOwner_.isEmpty())) {
        note_->setText(ui::tr("Warte auf Fedora-Profil.","Waiting for Fedora profile."));
        return;
    }
    const auto baseline=effective_;
    confirmedUs_=observed_.value("mono_us").toInteger(-1);
    ++epoch_;
    ++token_;
    state_=State::Starting;
    selected_=std::move(rule);
    automatic_=automatic;
    misses_=0;
    note_->clear();
    updateUi();
    if (target_.isEmpty() || effective_==target_) {
        confirmedUs_=sample_clock::readUs(CLOCK_MONOTONIC);
        if (!target_.isEmpty()) {
            auto ticket=ppd::request("application",requestedOwner_,effective_,target_);
            ticket["unchanged"]=true;
            energy::publishRequest(ticket);
            energy::publishRequest(ppd::outcome(ticket,true,effective_,{}));
        }
        activate();
        return;
    }
    permit_=std::make_shared<std::atomic<apps::Phase>>(apps::Phase::Checking);
    auto *watcher=new QFutureWatcher<apps::Result>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,token=token_,startedMs]{
        auto result=watcher->future().takeResult();
        watcher->deleteLater();
        if (token!=token_ || state_==State::Closed) return;
        permit_.reset();
        if (state_==State::Withdrawing) {
            lease_=std::move(result.lease);
            end(withdrawal_,false);
            return;
        }
        if (!result.lease) {end(result.error);return;}
        lease_=std::move(result.lease);
        confirmedUs_=result.confirmedUs;
        if (confirmedUs_<0 || !apps::Scan{startedMs,{},true}.current(sample_clock::bootMs())) {
            end(ui::tr("Profilbestätigung abgelaufen.","Profile confirmation expired."));
            return;
        }
        const QPointer<EnergyEditor> self(this);
        // A queued sensor update can overtake the worker completion.
        // Accept a newer observation only for this exact live hold.
        const bool newer=observed_.value("mono_us").toInteger()>=confirmedUs_;
        const bool accepted=control_ && (newer
            ? effective_==target_ && apps::ownHold(observed_,lease_)
            : control_->temporaryProfile(target_,confirmedUs_));
        if (!self || state_!=State::Starting || token!=token_) return;
        if (!accepted) {
            end(ui::tr("Eine neuere Fedora-Abfrage hat Vorrang.","A newer Fedora reading takes precedence."));
            return;
        }
        effective_=target_;
        activate();
    });
    const QPointer<EnergyEditor> self(this);
    const auto pin=pinCooling ? pinCooling() : nullptr;
    if (!self || state_==State::Closed) return;
    if (state_==State::Starting && (!control_ || control_->profileOwner()!=requestedOwner_ || effective_!=baseline ||
        blocked_ || !isEnabled() || !fresh_.remainingMs()))
        end(ui::tr("Ausgangszustand hat sich geändert.","Initial state has changed."));
    if (state_==State::Withdrawing) {
        watcher->deleteLater();
        permit_.reset();
        end(withdrawal_,false);
        return;
    }
    watcher->setFuture(QtConcurrent::run(apps::acquire,target_,baseline,permit_,startedMs,pin,requestedOwner_));
}
void EnergyEditor::activate() {
    if (!control_ || blocked_ || !fresh_.remainingMs()) {
        end(ui::tr("Keine aktuellen Messdaten.","No current readings."));
        return;
    }
    state_=State::Active;
    cooling_=selected_.cooling.has_value();
    note_->setText(cooling_?ui::tr("Lüfter angefordert. Status unter Kühlung.","Fans requested. See Cooling for status.")
                           :ui::tr("Fedora hat das Energieprofil bestätigt.","Fedora confirmed the power profile."));
    updateUi();
    if (cooling_) {
        const auto token=token_;
        const auto copy=*selected_.cooling;
        const QPointer<EnergyEditor> self(this);
        if ((!start_ || !stop_ || !start_(copy,token)) && self && token==token_ && state_==State::Active) {
            cooling_=false;
            end(ui::tr("Lüfterübernahme abgelehnt. Bitte Kühlung prüfen.","Fan request rejected. Check Cooling."));
        }
    }
}
void EnergyEditor::manualHandback() {
    // Retire any queued process scan. A profile hold completing after a manual
    // handback must not start a new program-controlled session.
    if (state_==State::Idle) ++epoch_;
    if (state_==State::Starting && selected_.cooling)
        end(ui::tr("Lüfteranforderung zurückgezogen.","Fan request withdrawn."));
}
void EnergyEditor::coolingEnded(quint64 token) {
    if (token!=token_ || !cooling_ || state_!=State::Active) return;
    cooling_=false;
    end(ui::tr("Lüfterregelung beendet. Profil freigegeben.","Fan control ended. Profile released."));
}
void EnergyEditor::end(const QString &message,bool suppress) {
    if (!active() || state_==State::Releasing || (state_==State::Withdrawing && permit_)) return;
    if (suppress && selected_.automatic) suppressed_.insert(apps::key(selected_.executable));
    ++epoch_;
    if (permit_) {
        state_=State::Withdrawing;
        withdrawal_=message;
        permit_->store(apps::Phase::Withdrawn);
        updateUi();
        return;
    }
    const bool releaseHold=bool(lease_);
    const bool stopCooling=std::exchange(cooling_,false);
    automatic_=false;
    state_=releaseHold?State::Releasing:State::Idle;
    note_->setText(message);
    updateUi();
    const auto token=token_;
    const QPointer<EnergyEditor> self(this);
    if (releaseHold) {
        effective_.clear();
        auto *watcher=new QFutureWatcher<apps::ReleaseResult>(this);
        connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,token,message] {
            const auto result=watcher->result();
            watcher->deleteLater();
            if (token!=token_ || state_!=State::Releasing) return;
            const QPointer<EnergyEditor> guard(this);
            if (control_ && result.error.isEmpty()) {
                const bool applied=control_->temporaryProfile(result.profile,result.confirmedUs);
                if (guard && applied) effective_=result.profile;
            } else if (control_) (void)control_->temporaryProfile({},monotonicUs());
            if (!guard || token!=token_ || state_!=State::Releasing) return;
            const auto activeName=result.profile.isEmpty()?ui::tr("unbekannt","unknown"):result.profile;
            note_->setText(message+" "+result.error+ui::tr(" Fedora danach: "," Fedora afterwards: ")+activeName);
            state_=State::Idle;
            updateUi();
        });
        watcher->setFuture(QtConcurrent::run(apps::release,std::move(lease_)));
        if (control_) (void)control_->temporaryProfile({},monotonicUs());
    }
    if (self && stopCooling && stop_) stop_(token);
}
void EnergyEditor::shutdown() {
    if (state_==State::Closed) return;
    memo_.flush();
    state_=State::Closed;
    ++epoch_;
    timer_.stop();
    if (permit_) permit_->store(apps::Phase::Withdrawn);
    lease_.reset();
    if (std::exchange(cooling_,false) && stop_) stop_(token_);
}
}
