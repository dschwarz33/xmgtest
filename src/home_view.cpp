#include "home_view.hpp"
#include "center_shell.hpp"
#include "center_art.hpp"
#include "language.hpp"
#include "quality.hpp"
#include "telemetry.hpp"
#include <QApplication>
#include <QClipboard>
#include <QDBusConnection>
#include <QDesktopServices>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QShortcut>
#include <QTableView>
#include <QTextDocument>
#include <QUrl>
#include <QtConcurrentRun>
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>

namespace ktc::home {
using namespace center;
namespace {
const QColor mint("#6de9b7"),blue("#85b7ff"),lilac("#bd9aff"),amber("#ffbc7a"),soft("#96a5bb");
const QString none=QStringLiteral("—");
QString number(double n,int digits=0) {return QLocale().toString(n,'f',digits);}
QString reading(QJsonValue v,const QString &unit,int digits=0,double divisor=1) {
    return v.isDouble()?number(v.toDouble()/divisor,digits)+" "+unit:none;
}
QVBoxLayout *panel(QLayout *parent,int margin=16) {
    auto *frame=new QFrame;
    frame->setObjectName("box");
    auto *body=new QVBoxLayout(frame);
    body->setContentsMargins(margin,margin,margin,margin);
    body->setSpacing(10);
    parent->addWidget(frame);
    return body;
}
QHBoxLayout *heading(QVBoxLayout *body,Icon glyph,const QString &title) {
    auto *row=new QHBoxLayout;
    row->setSpacing(9);
    row->addWidget(symbol(glyph,soft,19));
    row->addWidget(label(title,"heading"));
    body->addLayout(row);
    return row;
}
QPushButton *action(Icon glyph,const QString &text,const QString &hint={}) {
    auto *button=new QPushButton(text.isEmpty()?text:text+"  ");
    button->setObjectName(text.isEmpty()?"square":"route");
    button->setIcon(icon(glyph,text.isEmpty()?soft:mint));
    button->setLayoutDirection(Qt::RightToLeft);
    button->setCursor(Qt::PointingHandCursor);
    button->setAccessibleName(hint.isEmpty()?text:hint);
    button->setToolTip(hint);
    return button;
}
QPushButton *link(Shell *shell,const QString &text,const QString &key) {
    auto *button=action(Icon::Arrow,text);
    QObject::connect(button,&QPushButton::clicked,shell,[shell,key]{shell->go(key);});
    return button;
}
QVBoxLayout *pageLayout(QWidget *page) {
    auto *layout=new QVBoxLayout(page);
    layout->setContentsMargins(0,0,0,0);
    layout->setSpacing(15);
    return layout;
}
bool fresh(sample_clock::Stamp stamp,std::chrono::milliseconds ttl) {
    const auto age=sample_clock::ageUs(stamp,sample_clock::currentStamp());
    return age>=0 && sample_clock::millis(age)<ttl.count();
}
QString usbFeedback(usb::Result result) {
    using enum usb::Result;
    switch (result) {
    case Mounted:return ui::tr("Eingehängt.","Mounted.");
    case Ejected:return ui::tr("Ausgeworfen. Du kannst den Stick abziehen.","Ejected. You can unplug the drive.");
    case Unmounted:return ui::tr("Ausgehängt. Das Laufwerk unterstützt kein Abschalten.","Unmounted. The drive does not support power-off.");
    case OtherVolumes:return ui::tr("Ausgehängt. Weitere Laufwerke oder Partitionen bleiben aktiv.","Unmounted. Other drives or partitions remain active.");
    case PowerOffFailed:return ui::tr("Ausgehängt. Abschalten fehlgeschlagen.","Unmounted. Power-off failed.");
    case Busy:return ui::tr("Laufwerk in Benutzung. Schließe offene Dateien und Ordner.","Drive in use. Close open files and folders.");
    case Denied:return ui::tr("Berechtigung fehlt oder Vorgang abgebrochen.","Permission denied or operation cancelled.");
    case Changed:return ui::tr("Laufwerk oder Einhängezustand hat sich geändert. Bitte erneut prüfen.","Drive or mount state changed. Check the drive again.");
    case Unavailable:return ui::tr("Laufwerksdienst UDisks nicht erreichbar.","UDisks service unavailable.");
    case Failed:return ui::tr("Vorgang fehlgeschlagen. Prüfe das Laufwerk in der Dateiverwaltung.","Operation failed. Check the drive in the file manager.");
    case Unconfirmed:return ui::tr("Ergebnis unklar. Vor dem Abziehen den Laufwerksstatus prüfen.","Result unconfirmed. Check drive status before unplugging.");
    }
    return {};
}
}

// Draw a bounded 30-second line with its own local scale. Missing, stale
// and cross-suspend points are never interpolated.
class Spark final:public QWidget {
    struct Point {qint64 ms;QJsonValue value;};
    std::deque<Point> points_;
    QColor color_;
    double span_;
    int segment_=-1;
public:
    Spark(QColor color,double span):color_(color),span_(span) {
        setFixedHeight(39);
        setToolTip(ui::tr("Verlauf über 30 Sekunden mit eigener Skala","Last 30 seconds, independent scale"));
    }
    void append(qint64 ms,int segment,QJsonValue value) {
        if (segment!=segment_ || (!points_.empty() && points_.back().ms>=ms)) points_.clear();
        segment_=segment;
        points_.push_back({ms,value});
        while (points_.size()>size_t(limits::trendMs/defaultIntervalMs+1) || ms-points_.front().ms>limits::trendMs)
            points_.pop_front();
        update();
    }
private:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(QColor("#2b333e"),1,Qt::DashLine));
        p.drawLine(0,height()/2,width(),height()/2);
        double lo=std::numeric_limits<double>::max(),hi=std::numeric_limits<double>::lowest();
        for (const auto &point:points_) if (point.value.isDouble()) {
            lo=std::min(lo,point.value.toDouble());hi=std::max(hi,point.value.toDouble());
        }
        if (hi<lo) return;
        const double range=std::max(span_,hi-lo);
        QLinearGradient fill(0,0,0,height());
        fill.setColorAt(0,QColor(color_.red(),color_.green(),color_.blue(),74));
        fill.setColorAt(1,QColor(color_.red(),color_.green(),color_.blue(),0));
        QPainterPath path;
        double startX=0;
        const auto flush=[&] {
            if (path.elementCount()>1) {
                QPainterPath area=path;
                area.lineTo(path.currentPosition().x(),height());area.lineTo(startX,height());area.closeSubpath();
                p.fillPath(area,fill);
                p.strokePath(path,QPen(color_,1.9,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            }
            path=QPainterPath();
        };
        qint64 last=0;
        for (const auto &point:points_) {
            if (!point.value.isDouble() || point.ms-last>curve::maxAgeMs) flush();
            if (!point.value.isDouble()) continue;
            const auto x=3+(width()-7)*(1.-double(points_.back().ms-point.ms)/limits::trendMs);
            const auto y=height()*.5-(point.value.toDouble()-(hi+lo)/2)*(height()-9)/range;
            if (path.elementCount()==0) {startX=x;path.moveTo(x,y);}
            else path.lineTo(x,y);
            last=point.ms;
        }
        if (path.elementCount()) {
            p.setPen(Qt::NoPen);p.setBrush(color_);
            p.drawEllipse(path.currentPosition(),2.8,2.8);
        }
        flush();
    }
};
class Metric final:public QFrame {
    QLabel *value_,*suffix_,*detail_,*extra_;
    Spark *spark_;
public:
    Metric(Icon glyph,const QString &name,QColor color,double span) {
        setObjectName("box");
        auto *body=new QVBoxLayout(this);
        body->setContentsMargins(16,14,16,13);
        body->setSpacing(4);
        auto *top=new QHBoxLayout;
        top->setSpacing(8);
        top->addWidget(symbol(glyph,color));
        top->addWidget(label(name,"cardTitle"));
        top->addStretch();
        top->addWidget(extra_=label({},"small"));
        body->addLayout(top);
        auto *amount=new QHBoxLayout;
        amount->setSpacing(5);
        amount->addWidget(value_=label(none,"reading"));
        amount->addWidget(suffix_=label({},"readingUnit"));
        amount->addStretch();
        body->addLayout(amount);
        body->addWidget(spark_=new Spark(color,span));
        body->addWidget(detail_=label(none,"dim"));
    }
    void showValue(const QString &value,const QString &unit,const QString &detail,const QString &extra={}) {
        value_->setText(value);
        suffix_->setText(value==none?QString{}:unit);
        detail_->setText(detail);
        extra_->setText(extra);
    }
    void append(qint64 ms,int segment,const QJsonValue &value) {spark_->append(ms,segment,value);}
};
namespace {
class MetricGrid final:public QWidget {
    QGridLayout *grid_;
    std::array<Metric*,4> cards_;
    int columns_=0;
    void arrange(int columns) {
        if (columns==columns_) return;
        columns_=columns;
        for (auto *card:cards_) grid_->removeWidget(card);
        for (int i=0;i<int(cards_.size());++i) {
            grid_->setColumnStretch(i,i<columns?1:0);
            grid_->addWidget(cards_[i],i/columns,i%columns);
        }
    }
public:
    explicit MetricGrid(std::array<Metric*,4> cards):cards_(cards) {
        grid_=new QGridLayout(this);
        grid_->setContentsMargins(0,0,0,0);
        grid_->setSpacing(14);
        arrange(4);
    }
    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        arrange(event->size().width()<839?2:4);
    }
};
}

View::View(Shell *shell,Sources sources):QObject(shell),shell_(shell),sources_(sources) {
    hotplug_.setSingleShot(true);
    clearNotice_.setSingleShot(true);
    clickGuard_.setSingleShot(true);
    clickGuard_.setTimerType(Qt::PreciseTimer);
    connect(&hotplug_,&QTimer::timeout,this,[this] {
        if (diskBusy_) driveEvent();
        else scanDrives();
    });
    connect(&clickGuard_,&QTimer::timeout,this,&View::enableDriveActions);
    connect(&usbJob_,&QFutureWatcherBase::finished,this,[this] {
        changingUsb_=false;
        if (closing_) return;
        usbNotice_->setText(usbSubject_+" · "+usbFeedback(usbJob_.result()));
        usbSubject_.clear();
        usbNotice_->show();
        clearNotice_.start(limits::usbNoticeTime);
        disksAt_={};
        hotplug_.stop();
        scanDrives();
    });
    auto bus=QDBusConnection::systemBus();
    for (const auto *signal:{"InterfacesAdded","InterfacesRemoved"})
        bus.connect(usb::service,usb::root,"org.freedesktop.DBus.ObjectManager",
                    signal,this,SLOT(driveEvent()));
    bus.connect(usb::service,{},"org.freedesktop.DBus.Properties","PropertiesChanged",
                QStringList{usb::filesystem},{},this,SLOT(driveEvent()));
    periodic_.setInterval(limits::processPeriod);
    connect(&periodic_,&QTimer::timeout,this,&View::poll);
    for (auto *timer:{&expireTasks_,&expireDrives_}) {
        timer->setSingleShot(true);
        timer->setTimerType(Qt::PreciseTimer);
        connect(timer,&QTimer::timeout,this,&View::expire);
    }
    connect(&processes_,&QFutureWatcherBase::finished,this,[this] {
        processBusy_=false;
        if (!running_ || closing_) return;
        if (processGeneration_!=generation_) {poll();return;}
        const auto next=processes_.result();
        const auto age=sample_clock::millis(sample_clock::ageUs(next.stamp,sample_clock::currentStamp()));
        if (age<0 || age>=limits::processLifetime.count()) {expire();return;}
        auto list=rows(last_,next);
        last_=next;
        taskStatus_->setText(last_.partial?ui::tr("Teilliste","Partial list"):
            list.isEmpty()?ui::tr("Keine Daten","No data"):QString{});
        summary_.refresh(list);
        all_.refresh(std::move(list));
        expireTasks_.start(limits::processLifetime-std::chrono::milliseconds(age));
    });
    connect(&inventory_,&QFutureWatcherBase::finished,this,[this] {
        diskBusy_=false;
        if (!running_ || closing_) return;
        enableDriveActions();
        if (diskGeneration_!=generation_) {scanDrives();return;}
        const auto age=sample_clock::millis(sample_clock::ageUs(scanStarted_,sample_clock::currentStamp()));
        const auto ttl=std::chrono::duration_cast<std::chrono::milliseconds>(limits::diskLifetime);
        if (age<0 || age>=ttl.count()) {disksAt_={};displayDrives({});return;}
        disksAt_=scanStarted_;
        displayDrives(inventory_.result());
        expireDrives_.start(ttl-std::chrono::milliseconds(age));
    });
}
void View::clearTasks() {
    last_={};
    summary_.refresh({});
    all_.refresh({});
}
void View::expire() {
    // The timer clock can pause during suspend. Recheck both sample clocks
    // when the visible window receives its next live sample as well.
    if (last_.stamp.valid() && !fresh(last_.stamp,limits::processLifetime)) {
        clearTasks();
        taskStatus_->setText(ui::tr("Daten veraltet","Data stale"));
    }
    if (disksAt_.valid() && !fresh(disksAt_,limits::diskLifetime)) {
        disksAt_={};
        displayDrives({});
    }
}
void View::visible(bool enabled) {
    const bool disks=!closing_ && enabled && shell_->current()=="dashboard";
    const bool active=!closing_ && enabled && (disks || shell_->current()=="processes");
    if (active) expire();
    if (active==running_ && disks==showDisks_) return;
    showDisks_=disks;
    if (active!=running_) {
        running_=active;
        ++generation_;
        if (active) {
            periodic_.start();
            taskStatus_->setText(ui::tr("Wird geladen …","Loading …"));
        } else {
            periodic_.stop();expireTasks_.stop();expireDrives_.stop();
            clearTasks();disksAt_={};
            displayDrives({});
        }
    }
    if (running_) {
        if (!fresh(last_.stamp,limits::processPeriod)) poll();
        else if (showDisks_ && !fresh(disksAt_,limits::diskPeriod)) scanDrives();
    }
}
void View::shutdown() {
    closing_=true;
    if (update_) update_->shutdown();
    visible(false);
    hotplug_.stop();clickGuard_.stop();clearNotice_.stop();
}
void View::drainOnExit() {
    if (update_) update_->drainOnExit();
    // Normal quits wait for the user action in closeEvent. On session
    // teardown keep Qt's bus alive until the bounded worker returns.
    if (changingUsb_) usbJob_.waitForFinished();
    if (stopJob_.isRunning()) stopJob_.waitForFinished();
}
void View::poll() {
    if (!running_ || closing_) return;
    expire();
    if (!processBusy_) {
        processBusy_=true;processGeneration_=generation_;
        processes_.setFuture(QtConcurrent::run(sources_.processes));
    }
    if (showDisks_ && !fresh(disksAt_,limits::diskPeriod)) scanDrives();
}
void View::scanDrives() {
    if (diskBusy_ || changingUsb_ || !running_ || !showDisks_ || closing_) return;
    diskBusy_=true;diskGeneration_=generation_;
    enableDriveActions();
    scanStarted_=sample_clock::currentStamp();
    inventory_.setFuture(QtConcurrent::run(sources_.drives));
}
void View::driveEvent() {
    if (closing_ || changingUsb_) return;
    if (showDisks_) hotplug_.start(limits::hotplugDelay);
    else disksAt_={};
}
void View::enableDriveActions() {
    const bool idle=!diskBusy_ && !changingUsb_ && !closing_;
    refresh_->setEnabled(idle);
    for (int i=0;i<removable_->count();++i)
        for (auto *button:removable_->itemAt(i)->widget()->findChildren<QPushButton *>())
            button->setEnabled(idle && !clickGuard_.isActive());
}
void View::changeUsb(const Volume &selected) {
    if (!selected.target || closing_ || !running_ || !showDisks_ || changingUsb_ ||
        diskBusy_ || clickGuard_.isActive()) return;
    if (!fresh(disksAt_,limits::diskLifetime)) {scanDrives();return;}
    // Reserve the action before changing widgets. A refresh, double click
    // or page switch must never turn one request into its inverse.
    changingUsb_=true;
    clearNotice_.stop();
    clickGuard_.start(QApplication::doubleClickInterval());
    enableDriveActions();
    usbSubject_=selected.label.left(40)+" ("+selected.device+")";
    usbNotice_->setText(usbSubject_+" · "+(selected.mount.isEmpty()?ui::tr("Wird eingehängt …","Mounting …"):
                                                                  ui::tr("Wird ausgeworfen …","Ejecting …")));
    usbNotice_->show();
    usbJob_.setFuture(QtConcurrent::run(sources_.changeUsb,selected));
}
QWidget *View::dashboard() {
    auto *page=new QWidget;
    auto *layout=pageLayout(page);
    banner_=new Banner;
    banner_->open=[this]{shell_->go("gamermode");};
    layout->addWidget(banner_);
    metrics_={new Metric(Icon::Cpu,"CPU",mint,6),new Metric(Icon::Gpu,"GPU",blue,5),
              new Metric(Icon::Memory,"RAM",lilac,256),
              new Metric(Icon::Network,ui::tr("Netzwerk","Network"),amber,1024)};
    metrics_[0]->setToolTip(ui::tr("CPU-Temperatur (Tctl), Takt und Paketleistung","CPU temperature (Tctl), clock and package power"));
    metrics_[1]->setToolTip(ui::tr("GPU-Temperatur, Takt und Leistung","GPU temperature, clock and power"));
    metrics_[3]->setToolTip(ui::tr("Download und Upload auf der aktuellen Verbindung","Download and upload on the current connection"));
    layout->addWidget(new MetricGrid(metrics_));
    auto *devices=new QHBoxLayout;
    devices->setSpacing(15);
    auto *disk=panel(devices);
    auto *top=heading(disk,Icon::Drive,ui::tr("Datenträger","Drives"));
    top->addWidget(drives_=label(none,"small"));top->addStretch();
    storage_=new QVBoxLayout;
    disk->addLayout(storage_,1);
    auto *usb=panel(devices);
    auto *bar=heading(usb,Icon::Usb,ui::tr("USB-Laufwerke","USB drives"));
    bar->addWidget(usb_=label(none,"small"));bar->addStretch();
    refresh_=action(Icon::Refresh,{},ui::tr("Laufwerke aktualisieren","Refresh drives"));
    connect(refresh_,&QPushButton::clicked,this,&View::scanDrives);
    bar->addWidget(refresh_);
    removable_=new QVBoxLayout;
    usb->addLayout(removable_,1);
    usbNotice_=label({},"dim");
    usbNotice_->setObjectName("usbNotice");
    usbNotice_->setWordWrap(true);
    usbNotice_->hide();
    usb->addWidget(usbNotice_);
    connect(&clearNotice_,&QTimer::timeout,usbNotice_,&QLabel::hide);
    devices->setStretch(0,3);
    devices->setStretch(1,2);
    layout->addLayout(devices);
    displayDrives({});
    auto *programs=panel(layout);
    auto *links=heading(programs,Icon::Programs,ui::tr("Aktive Programme","Active programs"));
    links->addWidget(taskStatus_=label({},"small"));
    links->addStretch();
    links->addWidget(link(shell_,ui::tr("Alle Prozesse","All processes"),"processes"));
    programs->addWidget(summary_.table());
    layout->addStretch();
    return page;
}
QWidget *View::processes() {
    auto *page=new QWidget;
    auto *layout=pageLayout(page);
    auto *list=panel(layout);
    auto *header=heading(list,Icon::Programs,ui::tr("Eigene Prozesse","My processes"));
    header->addWidget(count_=label({},"dim"));
    header->addStretch();
    auto *query=new QLineEdit;
    query->setObjectName("processSearch");
    query->setClearButtonEnabled(true);
    query->setMinimumWidth(208);
    query->addAction(icon(Icon::Search,soft),QLineEdit::LeadingPosition);
    query->setPlaceholderText(ui::tr("Name oder PID suchen","Search name or PID"));
    query->setAccessibleName(query->placeholderText());
    header->addWidget(query);
    stop_=new QPushButton;
    stop_->setObjectName("stopTask");
    stop_->setCursor(Qt::PointingHandCursor);
    header->addWidget(stop_);
    auto *table=all_.table();
    list->addWidget(table,1);
    list->addWidget(outcome_=label({},"notice"));
    outcome_->setWordWrap(true);
    outcome_->hide();
    auto *explain=label(ui::tr("Gruppennamen anklicken, um einzelne Prozesse zu sehen. Entf öffnet die Rückfrage. Ein Strich steht für fehlende Daten.",
                               "Click a group name to see its processes. Delete opens a confirmation. A dash means unavailable."),"sub");
    explain->setWordWrap(true);
    list->addWidget(explain);
    connect(query,&QLineEdit::textChanged,&all_,&Tasks::filter);
    connect(&all_,&QAbstractItemModel::modelReset,this,[this]{
        count_->setText(QString::number(all_.matches())+(last_.partial?ui::tr(" · Teilliste"," · partial"):""));
        enableStop();
    });
    connect(table->selectionModel(),&QItemSelectionModel::selectionChanged,this,&View::enableStop);
    table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table,&QTableView::customContextMenuRequested,this,[this,table](QPoint position) {
        const auto cell=table->indexAt(position);
        if (!cell.isValid() || closing_ || stopping_) return;
        table->selectRow(cell.row());
        const auto targets=all_.selection();
        if (targets.isEmpty()) return;
        auto *menu=new QMenu(table);
        menu->setObjectName("taskMenu");
        connect(menu,&QMenu::aboutToHide,menu,&QObject::deleteLater);
        auto *end=menu->addAction(stop_->text());
        end->setEnabled(stop_->isEnabled());
        connect(end,&QAction::triggered,this,[this,targets] {
            // While the menu is open a live refresh may move or replace a row.
            if (targets==all_.selection()) requestStop();
        });
        menu->addSeparator();
        auto *copy=menu->addAction(targets.size()==1?ui::tr("PID kopieren","Copy PID"):ui::tr("PIDs kopieren","Copy PIDs"));
        connect(copy,&QAction::triggered,this,[targets] {
            QStringList ids;
            for (const auto &task:targets) ids<<QString::number(task.pid);
            QApplication::clipboard()->setText(ids.join(", "));
        });
        menu->popup(table->viewport()->mapToGlobal(position));
    });
    auto *shortcut=new QShortcut(QKeySequence::Delete,table);
    shortcut->setContext(Qt::WidgetShortcut);
    shortcut->setAutoRepeat(false);
    connect(shortcut,&QShortcut::activated,this,&View::requestStop);
    connect(stop_,&QPushButton::clicked,this,&View::requestStop);
    connect(&stopJob_,&QFutureWatcherBase::finished,this,[this]{
        stopping_=false;
        if (closing_) return;
        const auto result=stopJob_.result();
        QStringList status;
        if (result.exited) status<<ui::tr("%1 beendet","%1 exited").arg(result.exited);
        if (result.pending) status<<ui::tr("%1 angefordert, Ende noch offen","%1 requested, exit pending").arg(result.pending);
        if (result.changed) status<<ui::tr("%1 bereits beendet oder geändert","%1 gone or changed").arg(result.changed);
        if (result.failed) status<<ui::tr("%1 fehlgeschlagen","%1 failed").arg(result.failed);
        outcome_->setText(status.join("   ·   "));
        ++generation_;
        clearTasks();
        poll();
    });
    enableStop();
    return page;
}
void View::enableStop() {
    const auto selected=all_.selection();
    const bool allowed=!selected.isEmpty() && std::all_of(selected.begin(),selected.end(),mayStop);
    stop_->setEnabled(!closing_ && !stopping_ && allowed);
    stop_->setText(selected.size()>1?ui::tr("Gruppe beenden","End group"):ui::tr("Prozess beenden","End task"));
    stop_->setToolTip(!allowed && !selected.isEmpty()?ui::tr("Geschützter Prozess","Protected task"):QString{});
}
void View::requestStop() {
    if (closing_ || stopping_ || !stop_->isEnabled() || shell_->current()!="processes" ||
        !fresh(last_.stamp,limits::processLifetime)) return;
    const auto targets=all_.selection();
    if (targets.isEmpty() || !std::all_of(targets.begin(),targets.end(),mayStop)) return;
    stopping_=true;
    enableStop();
    QStringList ids;
    for (const auto &task:targets) ids<<QString::number(task.pid);
    const auto question=targets.size()==1?ui::tr("„%1“ (PID %2) beenden?","End “%1” (PID %2)?").arg(targets.first().name,ids.first()):
        ui::tr("Alle %1 angezeigten Prozesse mit dem Namen „%2“ beenden?","End all %1 listed processes named “%2”?")
            .arg(targets.size()).arg(targets.first().name);
    auto *dialog=new QMessageBox(QMessageBox::Warning,stop_->text(),question,QMessageBox::Cancel,shell_);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setTextFormat(Qt::PlainText);
    dialog->setInformativeText(ui::tr("Ungespeicherte Änderungen können verloren gehen.","Unsaved changes may be lost."));
    if (ids.size()>1) dialog->setDetailedText("PID "+ids.join(", "));
    auto *confirm=dialog->addButton(stop_->text(),QMessageBox::DestructiveRole);
    dialog->setDefaultButton(QMessageBox::Cancel);
    connect(dialog,&QMessageBox::finished,this,[this,dialog,confirm,targets] {
        if (closing_ || dialog->clickedButton()!=confirm) {
            stopping_=false;
            enableStop();
            return;
        }
        outcome_->show();
        if (shell_->current()!="processes" || !fresh(last_.stamp,limits::processLifetime) ||
            targets!=all_.selection()) {
            stopping_=false;
            enableStop();
            outcome_->setText(ui::tr("Auswahl geändert. Bitte erneut auswählen.","Selection changed. Select again."));
            return;
        }
        outcome_->setText(ui::tr("Beenden angefordert …","Requesting exit …"));
        stopJob_.setFuture(QtConcurrent::run(sources_.stop,targets));
    });
    dialog->open();
}

void View::displayDrives(const Inventory &drives) {
    for (auto *body:{storage_,removable_}) {
        while (auto *item=body->takeAt(0)) {
            delete item->widget();
            delete item;
        }
    }
    drives_->setText(drives.valid?QString::number(drives.drives):none);
    usb_->setText(drives.valid?QString::number(drives.usbDrives):none);
    for (const auto &volume:drives.volumes) {
        auto *body=volume.usb?removable_:storage_;
        auto *item=new QWidget;
        auto *row=new QVBoxLayout(item);
        row->setContentsMargins(0,0,0,0);row->setSpacing(6);
        auto *data=new QHBoxLayout;
        data->setSpacing(8);
        const auto title=volume.mount=="/"?ui::tr("System","System"):
            volume.label==volume.mount ? volume.mount.section('/',-1) : volume.label;
        auto *name=label({},"medium");
        name->setText(name->fontMetrics().elidedText(title.isEmpty()?volume.device:title,Qt::ElideMiddle,150));
        name->setToolTip(Qt::convertFromPlainText("/dev/"+volume.device+"   "+volume.mount));
        data->addWidget(name,1);
        const auto size=volume.size>0?QLocale().formattedDataSize(volume.size,1,QLocale::DataSizeSIFormat):none;
        QString usage=size;
        if (volume.used>=0 && volume.size>0)
            usage=QLocale().formattedDataSize(volume.used,1,QLocale::DataSizeSIFormat)+" / "+size;
        else if (volume.mount.isEmpty()) usage+=ui::tr(" · Nicht eingehängt"," · Not mounted");
        data->addWidget(label(usage,"dim"));
        if (volume.usb && !volume.mount.isEmpty()) {
            auto *open=action(Icon::Folder,{},ui::tr("In der Dateiverwaltung öffnen","Open in file manager"));
            connect(open,&QPushButton::clicked,this,[this,path=volume.mount] {
                if (running_ && showDisks_ && fresh(disksAt_,limits::diskLifetime) &&
                    !QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
                    shell_->message(ui::tr("Laufwerk konnte nicht geöffnet werden.","Could not open drive."));
            });
            data->addWidget(open);
        }
        if (volume.usb && volume.target) {
            const bool mount=volume.mount.isEmpty();
            const auto operation=mount?ui::tr("Einhängen","Mount"):ui::tr("Auswerfen","Eject");
            auto *button=action(mount?Icon::Mount:Icon::Eject,{},operation+" · "+title+" (/dev/"+volume.device+")");
            button->setToolTip(Qt::convertFromPlainText(button->accessibleName()));
            button->setProperty("usbAction",mount?"mount":"eject");
            button->setIcon(icon(mount?Icon::Mount:Icon::Eject,mount?mint:QColor("#ccd7e7")));
            connect(button,&QPushButton::clicked,this,[this,volume]{changeUsb(volume);});
            data->addWidget(button);
        }
        row->addLayout(data);
        if (volume.used>=0 && volume.size>0) {
            auto *bar=new QProgressBar;
            bar->setObjectName("usage");
            bar->setAccessibleName(title);
            bar->setFixedHeight(6);
            bar->setTextVisible(false);
            bar->setRange(0,int(limits::percent));
            bar->setValue(qRound(limits::percent*double(volume.used)/double(volume.size)));
            bar->setToolTip(QString::number(bar->value())+" %");
            row->addWidget(bar);
        }
        body->addWidget(item);
    }
    for (auto *body:{storage_,removable_}) {
        if (body->count()) continue;
        auto *placeholder=label(!drives.valid?ui::tr("Keine aktuellen Daten","No recent data"):
            body==removable_?ui::tr("Kein USB-Laufwerk verbunden","No USB drive connected"):
                              ui::tr("Keine Datenträger gefunden","No drives found"),"dim");
        placeholder->setAlignment(Qt::AlignCenter);
        placeholder->setMinimumHeight(57);
        placeholder->setWordWrap(true);
        body->addWidget(placeholder);
    }
    enableDriveActions();
}
QWidget *View::updates() {
    auto *page=new QWidget;
    auto *layout=pageLayout(page);
    auto *app=panel(layout,22);
    auto *head=heading(app,Icon::App,"XMG Thermik");
    head->addStretch();
    head->addWidget(label("Version " KTC_VERSION,"notice"));
    auto *source=new QHBoxLayout;
    source->addWidget(label(ui::tr("Testkanal   ·   GitHub","Test channel   ·   GitHub"),"dim"));
    auto *repo=action(Icon::Arrow,"dschwarz33/xmgtest");
    source->addWidget(repo);
    source->addStretch();
    app->addLayout(source);
    connect(repo,&QPushButton::clicked,this,[this]{
        if (!QDesktopServices::openUrl(QUrl("https://github.com/dschwarz33/xmgtest")))
            shell_->message(ui::tr("Browser konnte nicht geöffnet werden.","Could not open browser."));
    });
    update_=new AppUpdate(app);
    update_->notify=[this](const QString &text){
        if (shell_->current()!="update") shell_->message(text+"   ·   Dashboard → Update");
    };
    auto *fedora=panel(layout,22);
    auto *title=heading(fedora,Icon::Download,ui::tr("Fedora und Anwendungen","Fedora and apps"));
    title->addStretch();
    title->addWidget(label(ui::tr("Lokaler Dienst","Local service"),"notice"));
    auto *hint=label(ui::tr("Prüfe und installiere Fedora-Pakete, Flatpaks und weitere Anwendungen in der Updateverwaltung von szAV. Dort siehst du auch den Fortschritt.",
                            "Check and install Fedora packages, Flatpaks and other applications in the szAV update manager. Follow progress there."),"sub");
    hint->setWordWrap(true);
    fedora->addWidget(hint);
    auto *open=new QPushButton(ui::tr("Fedora-Updates in szAV öffnen","Open Fedora updates in szAV"));
    open->setObjectName("fedoraUpdates");
    open->setIcon(icon(Icon::Arrow,mint));
    open->setCursor(Qt::PointingHandCursor);
    open->setToolTip("http://127.0.0.1:8440/#updates");
    fedora->addWidget(open,0,Qt::AlignLeft);
    connect(open,&QPushButton::clicked,this,[this]{
        if (!QDesktopServices::openUrl(QUrl("http://127.0.0.1:8440/#updates")))
            shell_->message(ui::tr("szAV im Browser öffnen","Open szAV in your browser")+" · http://127.0.0.1:8440/#updates");
    });
    layout->addStretch();
    return page;
}

QWidget *View::gamer() {
    auto *page=new QWidget;
    auto *layout=pageLayout(page);
    auto *top=panel(layout,22);
    auto *head=heading(top,Icon::Game,ui::tr("Anwendungsprofile","Application profiles"));
    head->addStretch();
    head->addWidget(gamerState_=label({},"notice"));
    auto *intro=label(ui::tr("Wähle unter Energie ein Anwendungsprofil für Steam oder ein Spiel. Die WLAN-Automatik lässt sich separat einrichten.",
                              "Choose a profile for Steam or a game under Power. Wi-Fi automation is configured separately."),"dim");
    intro->setWordWrap(true);
    top->addWidget(intro);
    auto *profiles=new QHBoxLayout;
    profiles->addWidget(automation_=label({},"medium"),1);
    auto *manage=action(Icon::Arrow,ui::tr("Profile verwalten","Manage profiles"));
    connect(manage,&QPushButton::clicked,this,[this]{if (manageProfiles) manageProfiles();});
    profiles->addWidget(manage);
    top->addLayout(profiles);
    const auto section=[&](Icon glyph,const QString &name,const QString &key) {
        auto *body=panel(layout,20);
        auto *bar=heading(body,glyph,name);
        bar->addStretch();
        bar->addWidget(link(shell_,ui::tr("Öffnen","Open"),key));
        auto *line=label(none,"dim");
        line->setWordWrap(true);
        body->addWidget(line);
        return line;
    };
    fans_=section(Icon::Fan,ui::tr("Kühlung","Cooling"),"cooling");
    power_=section(Icon::Power,ui::tr("Energie","Power"),"energy");
    wifi_=section(Icon::Network,ui::tr("Netzwerk","Network"),"gaming");
    layout->addStretch();
    return page;
}
void View::samples(const QJsonObject &row) {
    int remaining=curve::maxAgeMs;
    const auto net=liveNetwork(row,remaining);
    const auto time=row.value("elapsed_ms").toInteger();
    const auto segment=row.value("segment").toInt();
    int slot=0;
    for (const auto *key:{"cpu_c","gpu_c","ram_used_mib"})
        metrics_[slot++]->append(time,segment,quality::usable(row,key)?row.value(key):QJsonValue{});
    metrics_.back()->append(time,segment,net.value("rx_Bps"));
}
void View::show(const QJsonObject &fresh,const QJsonObject &network,const QJsonObject &gaming,
                const QString &profile,const ApplicationStatus &app) {
    const auto chip=[&](int index,const QString &key) {
        const auto temperature=fresh[key+"_c"];
        metrics_[index]->showValue(temperature.isDouble()?number(temperature.toDouble(),1):none,"°C",
            reading(fresh[key+"_mhz"],"GHz",2,limits::decimal)+"   ·   "+reading(fresh[key+"_w"],"W",1),
            reading(fresh[key+"_pct"],"%"));
    };
    chip(0,"cpu");chip(1,"gpu");
    const auto used=fresh["ram_used_mib"].toDouble(-1),total=fresh["ram_total_mib"].toDouble(-1);
    metrics_[2]->showValue(used>=0 && total>0 && used<=total?number(used/total*limits::percent):none,"%",
        used>=0 && total>0 && used<=total?number(used/limits::binary,1)+" / "+number(total/limits::binary,1)+" GiB":none);
    const auto rx=network["rx_Bps"],tx=network["tx_Bps"];
    const auto down=rx.isDouble()?transfer(rx.toDouble()):none;
    const auto connection=network["type"]=="wifi"?ui::tr("WLAN","Wi-Fi"):network["type"]=="ethernet"?QString("LAN"):
        network["type"]=="vpn"?QString("VPN"):QString{};
    metrics_[3]->showValue(rx.isDouble()?"↓ "+down.section(' ',0,0):none,down.section(' ',1),
                           tx.isDouble()?"↑ "+transfer(tx.toDouble()):none,connection);
    const bool wifi=gaming["profile_confirmed"]==true;
    const bool automatic=gaming["mode"]=="automatic";
    const bool active=wifi || !app.name.isEmpty();
    const bool unclear=gaming["uncertain"]==true || (gaming["mode"]!="off" && !gaming["fresh"].toBool());
    const auto status=active?ui::tr("Aktiv","Active"):unclear?ui::tr("Unbestätigt","Unconfirmed"):
        app.busy?ui::tr("Wechsel läuft","Switching"):(automatic || app.ready)?ui::tr("Bereit","Ready"):ui::tr("Aus","Off");
    const auto detail=!app.name.isEmpty()?ui::tr("Anwendungsprofil · ","Application profile · ")+app.name:
        wifi?ui::tr("WLAN-Profil aktiv","Wi-Fi profile active"):
        app.ready?ui::tr("Automatik wartet auf eine Anwendung","Waiting for an application"):
        ui::tr("Profile für Kühlung, Energie und Netzwerk","Cooling, power and network profiles");
    banner_->status(status,detail,active);
    gamerState_->setText(!app.name.isEmpty()?ui::tr("Aktiv","Active"):app.busy?ui::tr("Wechsel läuft","Switching"):
                         app.ready?ui::tr("Bereit","Ready"):ui::tr("Inaktiv","Inactive"));
    automation_->setText(app.name.isEmpty()?ui::tr("Kein aktives Anwendungsprofil","No active application profile"):app.name);
    power_->setText(ui::tr("Fedora-Profil  ·  ","Fedora profile  ·  ")+profile);
    const auto fan=fresh["fan_mode"];
    fans_->setText(fan=="program"?ui::tr("Programmsteuerung","Application control"):
                   fan=="mainboard"?ui::tr("Mainboard","Firmware"):ui::tr("Steuerung nicht bestätigt","Control unconfirmed"));
    wifi_->setText(wifi?ui::tr("WLAN-Profil bestätigt","Wi-Fi profile confirmed"):unclear?ui::tr("Status unbestätigt","Status unconfirmed"):
                   automatic?ui::tr("WLAN-Automatik eingeschaltet","Wi-Fi automation enabled"):ui::tr("WLAN-Automatik aus","Wi-Fi automation off"));
}
}
