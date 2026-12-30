#include "mode_rules.hpp"
#include "center_art.hpp"
#include "language.hpp"
#include "sampleclock.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QFutureWatcher>
#include <QLabel>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace ktc::modes {
namespace {
// QLineEdit propagates Return to the dialog after emitting returnPressed.
// Here it adds one application to the draft, never accepts the dialog.
class AppSearch final:public QLineEdit {
    void keyPressEvent(QKeyEvent *event) override {
        const bool enter=event->key()==Qt::Key_Return || event->key()==Qt::Key_Enter;
        if (!enter || !event->isAutoRepeat()) QLineEdit::keyPressEvent(event);
        if (enter) event->accept();
    }
};
// Treat the whole application row as a checkbox, including the icon and name.
class AppDelegate final:public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    bool editorEvent(QEvent *event,QAbstractItemModel *model,const QStyleOptionViewItem &cell,
                     const QModelIndex &item) override {
        if (event->type()==QEvent::MouseButtonRelease) {
            const auto *click=static_cast<QMouseEvent *>(event);
            if (click->button()==Qt::LeftButton && cell.rect.contains(click->pos()) &&
                item.flags().testFlag(Qt::ItemIsUserCheckable) && item.flags().testFlag(Qt::ItemIsEnabled)) {
                const bool on=item.data(Qt::CheckStateRole).toInt()==Qt::Checked;
                return model->setData(item,on?Qt::Unchecked:Qt::Checked,Qt::CheckStateRole);
            }
        }
        return QStyledItemDelegate::editorEvent(event,model,cell,item);
    }
};
}
RulePicker::RulePicker(const Config &before,int index):index_(index) {
    using ui::tr;
    const auto &current=before.modes[index];
    auto *right=new QVBoxLayout(this);
    right->setContentsMargins(0,0,0,0);
    right->setSpacing(10);
    auto *appHeader=new QHBoxLayout;
    appHeader->addWidget(center::label(tr("Wenn eine App läuft","When an app runs"),"heading"));
    appHeader->addStretch();
    auto *selected=new QCheckBox;
    selected->setObjectName("modeSelectedOnly");
    appHeader->addWidget(selected);
    right->addLayout(appHeader);
    auto *search=new AppSearch;
    search->setClearButtonEnabled(true);
    search->setMaxLength(apps::maxExecutable);
    search->addAction(center::icon(center::Icon::Search,QColor("#89bdff")),QLineEdit::LeadingPosition);
    search->setObjectName("modeSearch");
    search->setPlaceholderText(tr("Suchen oder Dateiname …","Search or enter filename …"));
    auto *add=new QPushButton(tr("Hinzufügen","Add"));
    add->setAutoDefault(false);
    auto *row=new QHBoxLayout;
    row->addWidget(search);
    row->addWidget(add);
    auto *programs=programs_=new QListWidget;
    programs->setItemDelegate(new AppDelegate(programs));
    programs->setAccessibleName(tr("Auslösende Anwendungen","Trigger applications"));
    programs->setObjectName("modePrograms");
    programs->setMinimumSize(280,160);
    programs->setSpacing(3);
    programs->setUniformItemSizes(true);
    programs->setStyleSheet("QListWidget{border:1px solid #29313d;border-radius:8px;}"
                            "QListWidget::item{padding:4px;} QListWidget::item:hover{background:#233e39;}");
    programs->setSelectionMode(QAbstractItemView::NoSelection);
    right->addLayout(row);
    right->addWidget(programs,1);
    auto *returnRow=new QHBoxLayout;
    returnRow->addWidget(center::label(tr("Danach","Afterwards"),"sub"));
    auto *after=after_=new QComboBox;
    after->setObjectName("modeAfter");
    after->setAccessibleName(tr("Modus nach dem Beenden aller Apps","Mode after all apps exit"));
    after->addItem(tr("Standard · ","Default · ")+name(before.fallback),useDefault);
    for (int other:order) if (index!=other) after->addItem(name(other),other);
    after->setCurrentIndex(after->findData(current.after));
    returnRow->addWidget(after,1);
    right->addLayout(returnRow);
    auto *notice=center::label({},"sub");
    notice->setObjectName("ruleSentence");
    notice->setStyleSheet("color:#a1adbf;font-size:13px");
    notice->setWordWrap(true);
    notice->setTextFormat(Qt::PlainText);
    right->addWidget(notice);
    const auto filter=[=]{
        int marked=0;
        int moving=0;
        bool steam=false;
        QString first;
        for (int i=0;i<programs->count();++i) {
            auto *item=programs->item(i);
            const bool checked=item->checkState()==Qt::Checked;
            if (checked && !marked) first=item->text();
            marked+=int(checked);
            if (checked && item->data(Qt::UserRole+1).isValid()) ++moving;
            if (checked && item->text()=="steam") steam=true;
            item->setHidden((selected->isChecked() && !checked) ||
                            !item->text().contains(search->text().trimmed(),Qt::CaseInsensitive));
        }
        selected->setText(tr("Nur ausgewählte (%1)","Selected only (%1)").arg(marked));
        after->setEnabled(marked>0);
        const auto next=after->currentData().toInt()==useDefault?before.fallback:after->currentData().toInt();
        QString summary;
        if (!marked) {
            summary=tr("Ohne Auswahl gibt es für diesen Modus keine App-Regel.",
                       "Without a selection there is no app rule for this mode.");
        } else {
            // Reserve room for the translated mode names on compact screens.
            constexpr int previewNamePx=165; // Logical pixels for one app name.
            auto title=notice->fontMetrics().elidedText(first,Qt::ElideMiddle,previewNamePx);
            if (marked>1) title+=QString(" +%1").arg(marked-1);
            summary=title+"   →   "+name(index)+"   →   "+name(next);
            if (next==index) summary+=tr("\nDieser Modus bleibt als Standard aktiv.","\nThis mode stays active as the default.");
            if (steam) summary+=tr("\nSolange Steam läuft, gilt die Regel auch nach Spielende.",
                                   "\nWhile Steam is running, the rule still applies after you quit a game.");
        }
        if (moving) summary+=tr("\nApps aus anderen Modi werden hierher verschoben (%1).",
                                "\nApps from other modes will move here (%1).").arg(moving);
        notice->setText(summary);
    };
    QObject::connect(after,&QComboBox::currentIndexChanged,this,filter);
    const auto items=std::make_shared<QHash<QString,QListWidgetItem *>>();
    const auto defaultIcon=center::icon(center::Icon::App,QColor("#89bdff"));
    const auto append=[=](const QString &exe,bool checked) {
        const auto key=apps::key(exe);
        if (auto *item=items->value(key)) {
            if (checked) item->setCheckState(Qt::Checked);
            return;
        }
        const QSignalBlocker block(programs);
        auto *item=new QListWidgetItem(QIcon::fromTheme(exe,defaultIcon),exe,programs);
        item->setToolTip(exe.toHtmlEscaped());
        for (const auto other:order) {
            if (other==index) continue;
            for (const auto &existing:before.modes[other].programs) {
                if (apps::key(existing)!=key) continue;
                item->setData(Qt::UserRole+1,name(other));
                item->setToolTip(exe.toHtmlEscaped()+" · "+tr("Zugeordnet zu ","Assigned to ")+name(other));
                item->setForeground(QColor("#ffb573"));
            }
        }
        items->insert(key,item);
        item->setCheckState(checked?Qt::Checked:Qt::Unchecked);
    };
    for (const auto &exe:current.programs) append(exe,true);
    for (const auto other:order) if (other!=index)
        for (const auto &exe:before.modes[other].programs) append(exe,false);
    append("steam",false);
    append("PathOfExileSteam.exe",false);
    filter();
    QObject::connect(selected,&QCheckBox::toggled,this,filter);
    QObject::connect(programs,&QListWidget::itemChanged,this,filter);
    auto *processes=new QFutureWatcher<apps::Scan>(this);
    QObject::connect(processes,&QFutureWatcherBase::finished,this,[=]{
        const auto scan=processes->result();
        if (!scan.current(sample_clock::bootMs())) {
            notice->setText(tr("App-Liste nicht aktuell. Gib den Dateinamen ein.",
                               "App list unavailable. Enter the filename."));
            return;
        }
        auto names=scan.found.values();
        names.sort(Qt::CaseInsensitive);
        for (const auto &exe:names) append(exe,false);
        filter();
    });
    processes->setFuture(QtConcurrent::run(apps::running));
    QObject::connect(search,&QLineEdit::textChanged,this,filter);
    QObject::connect(add,&QPushButton::clicked,this,[=]{
        const auto exe=search->text().trimmed();
        if (!apps::validExecutable(exe)) {
            notice->setText(tr("Nur den Dateinamen ohne Pfad eingeben.","Enter a filename without its path."));
            return;
        }
        append(exe,true);
        search->clear();
        filter();
    });
    QObject::connect(search,&QLineEdit::returnPressed,add,&QPushButton::click);
}
bool RulePicker::apply(Config &next) const {
    QStringList names;
    for (int i=0;i<programs_->count();++i) {
        const auto *item=programs_->item(i);
        if (item->checkState()==Qt::Checked) names.append(item->text());
    }
    if (names.size()>maxPrograms || after_->currentIndex()<0) return false;
    auto &mode=next.modes[index_];
    mode.programs=names;
    mode.after=names.isEmpty()?useDefault:after_->currentData().toInt();
    // Move assignments atomically. Program aliases share one canonical key.
    QSet<QString> keys;
    for (const auto &exe:names) keys.insert(apps::key(exe));
    for (int other:order) {
        if (other==index_) continue;
        auto &m=next.modes[other];
        m.programs.removeIf([&](const QString &v){return keys.contains(apps::key(v));});
        if (m.programs.isEmpty()) m.after=useDefault;
    }
    return true;
}
}
