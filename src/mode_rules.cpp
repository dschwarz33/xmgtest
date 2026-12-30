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
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <QtConcurrentRun>
#include <algorithm>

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
// The list shows a single snapshot, never a claim of continuous monitoring.
enum AppRole { AssignedMode=Qt::UserRole+1,SeenAtOpen };
// Minimum row height and text inset in logical pixels.
constexpr int appRowHeight=36,appInset=10;
// Treat the whole application row as a checkbox, including the icon and name.
class AppDelegate final:public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem &cell,const QModelIndex &item) const override {
        auto size=QStyledItemDelegate::sizeHint(cell,item);
        size.setHeight(std::max(size.height(),appRowHeight));
        return size;
    }
    void paint(QPainter *p,const QStyleOptionViewItem &cell,const QModelIndex &item) const override {
        auto row=cell;
        const auto bounds=cell.rect.adjusted(0,0,-appInset,0);
        const auto text=ui::tr("Beim Öffnen aktiv","Running at open");
        const auto labelWidth=cell.fontMetrics.horizontalAdvance(text);
        // Keep enough space for the name and checkbox in narrow editors.
        const bool show=item.data(SeenAtOpen).toBool() && bounds.width()>=3*labelWidth;
        if (show) row.rect.setRight(bounds.right()-labelWidth-appInset);
        p->save();
        if (item.data(Qt::CheckStateRole).toInt()==Qt::Checked) {
            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(Qt::NoPen);
            p->setBrush(QColor("#1c3533"));
            p->drawRoundedRect(cell.rect,6,6);
        }
        QStyledItemDelegate::paint(p,row,item);
        if (show) {
            p->setPen(QColor("#71dcc1"));
            p->drawText(bounds,Qt::AlignVCenter|Qt::AlignRight,text);
        }
        p->restore();
    }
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
    appHeader->addWidget(center::label(tr("Anwendungen","Applications"),"heading"));
    appHeader->addStretch();
    auto *selected=new QCheckBox;
    selected->setObjectName("modeSelectedOnly");
    appHeader->addWidget(selected);
    right->addLayout(appHeader);
    auto *condition=condition_=new QComboBox;
    condition->setAccessibleName(tr("Bedingung","Condition"));
    condition->setObjectName("modeCondition");
    condition->addItem(tr("Mindestens eine ausgewählte App läuft","Any selected app is running"),false);
    condition->addItem(tr("Alle ausgewählten Apps laufen","All selected apps are running"),true);
    condition->setCurrentIndex(condition->findData(current.requireAll));
    right->addWidget(condition);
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
    returnRow->addWidget(center::label(tr("Sonst","Otherwise"),"sub"));
    auto *after=after_=new QComboBox;
    after->setObjectName("modeAfter");
    after->setAccessibleName(tr("Rückkehrmodus ohne passende Regel","Return mode without a matching rule"));
    if (index!=Gamer) after->addItem(tr("Standard · ","Default · ")+name(before.fallback),useDefault);
    for (int other:order) if (index!=other) after->addItem(name(other),other);
    after->setCurrentIndex(after->findData(index==Gamer?returnMode(before,index):current.after));
    after->setPlaceholderText(tr("Rückkehr wählen","Choose return mode"));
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
            if (checked && item->data(AssignedMode).isValid()) ++moving;
            if (checked && item->text()=="steam") steam=true;
            item->setHidden((selected->isChecked() && !checked) ||
                            !item->text().contains(search->text().trimmed(),Qt::CaseInsensitive));
        }
        selected->setText(tr("Nur ausgewählte (%1)","Selected only (%1)").arg(marked));
        condition->setEnabled(marked>1);
        const bool all=marked>1 && condition->currentData().toBool();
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
            if (marked>1) title=all?tr("Alle %1 Apps","All %1 apps").arg(marked):
                                     tr("Eine von %1 Apps","Any of %1 apps").arg(marked);
            if (after->currentIndex()<0) title.clear();
            summary=title.isEmpty()?tr("Wähle einen Rückkehrmodus.","Choose a return mode."):
                                     title+"   →   "+name(index)+"   →   "+name(next);
            if (next==index) summary+=tr("\nDieser Modus bleibt als Standard aktiv.","\nThis mode stays active as the default.");
            if (steam && !all) summary+=tr("\nSolange Steam läuft, gilt die Regel auch nach Spielende.",
                                   "\nWhile Steam is running, the rule still applies after you quit a game.");
        }
        if (moving) summary+=tr("\nApps aus anderen Modi werden hierher verschoben (%1).",
                                "\nApps from other modes will move here (%1).").arg(moving);
        notice->setText(summary);
    };
    QObject::connect(condition,&QComboBox::currentIndexChanged,this,filter);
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
                item->setData(AssignedMode,name(other));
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
        const QSignalBlocker block(programs);
        for (const auto &exe:names) {
            append(exe,false);
            auto *item=items->value(apps::key(exe));
            item->setData(SeenAtOpen,true);
            item->setData(Qt::AccessibleDescriptionRole,tr("Beim Öffnen aktiv","Running at open"));
        }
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
    if (names.size()>maxPrograms || (!names.isEmpty() && after_->currentIndex()<0)) return false;
    auto &mode=next.modes[index_];
    mode.programs=names;
    mode.requireAll=names.size()>1 && condition_->currentData().toBool();
    if (names.isEmpty()) mode.after=useDefault;
    else if (index_!=Gamer) mode.after=after_->currentData().toInt();
    else if (after_->currentData().toInt()!=returnMode(next,Gamer) || next.fallback==Gamer) {
        // One explicit choice controls startup and return. Preserve differing
        // legacy choices until the user actually changes this setting.
        next.fallback=after_->currentData().toInt();
        mode.after=useDefault;
    }
    // Move assignments atomically. Program aliases share one canonical key.
    QSet<QString> keys;
    for (const auto &exe:names) keys.insert(apps::key(exe));
    for (int other:order) {
        if (other==index_) continue;
        auto &m=next.modes[other];
        m.programs.removeIf([&](const QString &v){return keys.contains(apps::key(v));});
        if (m.programs.size()<2) m.requireAll=false;
        if (m.programs.isEmpty()) m.after=useDefault;
    }
    return true;
}
}
