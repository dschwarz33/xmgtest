#include "oasis_profile_bar.hpp"
#include "oasis_curve_editor.hpp"
#include "language.hpp"
#include <QComboBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScopeGuard>
#include <QVBoxLayout>

namespace ktc::oasis_curve {
ProfileBar::ProfileBar(Editor *editor):editor_(editor),entries_(profiles()) {
    auto *box=new QVBoxLayout(this);
    box->setContentsMargins(0,0,0,0);
    auto *row=new QHBoxLayout;
    box->addLayout(row);
    names_=new QComboBox;
    names_->setObjectName("oasisProfiles");
    names_->setAccessibleName(ui::tr("Gespeicherte Kühlprofile","Saved cooling profiles"));
    names_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    names_->setMinimumContentsLength(12);
    names_->setPlaceholderText(ui::tr("Eigene Profile","My profiles"));
    row->addWidget(names_,1);
    row->addWidget(save_=new QPushButton(ui::tr("Profil speichern …","Save profile …")));
    save_->setObjectName("oasisSaveProfile");
    row->addWidget(delete_=new QPushButton(ui::tr("Löschen …","Delete …")));
    delete_->setObjectName("oasisDeleteProfile");
    notice_=new QLabel;
    notice_->setWordWrap(true);
    notice_->setTextFormat(Qt::PlainText);
    notice_->setObjectName("notice");
    box->addWidget(notice_);
    notice_->setVisible(!entries_);
    if (!entries_) notice_->setText(ui::tr("Profile nicht lesbar.","Unable to read profiles."));
    connect(names_,&QComboBox::activated,this,[this](int i){
        if (locked_ || editing_ || !entries_ || i<0 || !entries_->contains(names_->itemText(i))) return;
        const auto name=names_->itemText(i);
        editor_->loadProfile(entries_->value(name));
        lastSelection_=name;
        names_->setCurrentIndex(i);
        notice_->hide();
        setLocked(locked_);
    });
    connect(save_,&QPushButton::clicked,this,[this]{save(false);});
    connect(delete_,&QPushButton::clicked,this,[this]{save(true);});
    connect(editor_,&Editor::draftChanged,this,[this]{
        notice_->hide();
        if (entries_) {
            names_->setCurrentIndex(names_->findText(entries_->key(editor_->curve())));
            setLocked(locked_);
        }
    });
    render(entries_?entries_->key(editor_->curve()):QString{});
}
void ProfileBar::render(const QString &selection) {
    lastSelection_=selection;
    names_->clear();
    if (entries_) names_->addItems(entries_->keys());
    names_->setCurrentIndex(names_->findText(selection));
    setLocked(locked_);
}
void ProfileBar::setLocked(bool lock) {
    locked_=lock;
    const bool ready=entries_ && !locked_ && !editing_;
    names_->setEnabled(ready && names_->count()>0);
    save_->setEnabled(ready);
    delete_->setEnabled(ready && names_->currentIndex()>=0);
}
void ProfileBar::save(bool remove) {
    if (editing_ || locked_ || !entries_) return;
    editing_=true;
    setLocked(locked_);
    const auto done=qScopeGuard([this]{editing_=false;setLocked(locked_);});
    const auto draft=editor_->curve();
    auto next=*entries_;
    auto name=names_->currentText();
    if (!remove) {
        if (name.isEmpty() && next.contains(lastSelection_)) name=lastSelection_;
        bool ok=false;
        name=QInputDialog::getText(this,ui::tr("Kühlprofil speichern","Save cooling profile"),
            ui::tr("Name für Lüfter- und Pumpenkurve","Name for fan and pump curves"),
            QLineEdit::Normal,name,&ok).trimmed();
        if (!ok) return;
    }
    const auto message=[this](const QString &text){notice_->setText(text);notice_->show();};
    if (!profileName(name)) {
        message(ui::tr("Bitte einen Namen mit bis zu %1 Zeichen eingeben.","Enter a name of up to %1 characters.").arg(maxProfileChars));
        return;
    }
    if (next.contains(name)) {
        const auto prompt=remove?ui::tr("Profil „%1“ löschen?","Delete profile “%1”?"):
                                 ui::tr("Profil „%1“ überschreiben?","Replace profile “%1”?");
        QMessageBox confirm(QMessageBox::Question,ui::tr("Kühlprofil","Cooling profile"),
            prompt.arg(name)+ui::tr("\nKopien in Modi bleiben unverändert.","\nCopies in modes stay unchanged."),
            QMessageBox::Yes|QMessageBox::Cancel,this);
        confirm.setTextFormat(Qt::PlainText);
        confirm.setDefaultButton(QMessageBox::Cancel);
        if (confirm.exec()!=QMessageBox::Yes) return;
    } else if (remove) return;
    else if (next.size()>=maxProfiles) {
        message(ui::tr("Bis zu %1 eigene Profile sind möglich.","You can save up to %1 profiles.").arg(maxProfiles));
        return;
    }
    if (remove) next.remove(name);
    else next[name]=draft;
    if (locked_ || draft!=editor_->curve() || !saveProfiles(*entries_,next)) {
        message(ui::tr("Speichern fehlgeschlagen. Kurven oder Profildatei prüfen.","Could not save. Check the curves or profile file."));
        return;
    }
    entries_=next;
    render(remove?QString{}:name);
    message(remove?ui::tr("Profil gelöscht.","Profile deleted."):ui::tr("Profil gespeichert.","Profile saved."));
}
}
