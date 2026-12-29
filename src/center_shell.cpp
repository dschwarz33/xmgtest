#include "center_shell.hpp"
#include "center_art.hpp"
#include "language.hpp"
#include <QApplication>
#include <QButtonGroup>
#include <QFrame>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTabBar>
#include <QTextDocument>
#include <QVBoxLayout>

namespace ktc::center {
QString styleSheet() {
    return QStringLiteral(R"(
QWidget {color:#ebeff5; font:14px "Noto Sans"; selection-background-color:#25554f;}
QMainWindow, QDialog, QWidget#center, QMenu, QScrollArea {background:#0e1116;}
QMenu#taskMenu {padding:5px;border:1px solid #394555;background:#181e27;}
QMenu#taskMenu::item {padding:7px 22px 7px 13px;border-radius:5px;}
QMenu#taskMenu::item:selected {color:#81edc7;background:#233e39;}
QMenu#taskMenu::item:disabled {color:#778495;}
QMenu#taskMenu::separator {margin:4px 8px;height:1px;background:#313d4d;}
QScrollArea>QWidget>QWidget {background:transparent;}
QLabel {background:transparent;border:none;}
QLabel#sub {color:#a1adbf;font-size:13px}
QLabel#title {font-size:25px;font-weight:700}
QLabel#heading {font-size:16px;font-weight:650}
QLabel#notice {color:#6be5bf}
QLabel#metric {font-size:28px;font-weight:650}
QFrame#box {background:#181d25;border:1px solid #29313d;border-radius:13px}
QPushButton,QComboBox,QSpinBox,QDoubleSpinBox,QLineEdit {background:#212935;padding:7px 12px;border:1px solid #394555;border-radius:8px;font-weight:550}
QLineEdit {background:#10141b;font-weight:400;}
QPushButton:hover,QComboBox:hover {background:#2c3846;border-color:#536176;}
QPushButton:pressed {background:#174e45}
QPushButton:focus,QComboBox:focus,QLineEdit:focus,QSpinBox:focus {border-color:#5ce6b2}
QPushButton:checked {background:#163d34;color:#75efbf;border-color:#326351}
QPushButton#record,QPushButton#configure {background:#6ce9b8;color:#0b241e;font-weight:700;border:0;padding:9px 16px}
QPushButton#record:hover,QPushButton#configure:hover {background:#99f8d3}
QPushButton#record:checked {background:#ffb573;color:#312012}
QPushButton#stopTask:enabled {color:#ffb8ad;background:#41292c;border-color:#6e3c40;}
QPushButton#stopTask:hover:enabled {background:#63363a;border-color:#cf7d73;}
QPushButton:disabled,QSpinBox:disabled,QComboBox:disabled,QLineEdit:disabled {color:#7b899b;border-color:#2a323e;background:#191e26}
QTabWidget::pane {border:0;border-top:1px solid #2a323d;}
QTabBar::tab {padding:9px 13px;border-bottom:2px solid transparent;color:#a6b0c1;font-weight:600;}
QTabBar::tab:selected {color:#6ce9b8;border-color:#6ce9b8}
QTabBar::tab:hover {color:#c0f7df;background:#17242a}
QComboBox QAbstractItemView,QTableView,QListView,QTreeView,QTextEdit,QPlainTextEdit {background:#151a22;selection-background-color:#244039;}
QHeaderView::section,QTableCornerButton::section {background:#202631;color:#b5c3d6;border:0;padding:5px}
QCheckBox {color:#d5dfe9;spacing:8px}
QCheckBox:disabled {color:#8491a4}
QCheckBox::indicator {border:1px solid #677991;width:15px;height:15px;border-radius:4px;background:#111720}
QCheckBox::indicator:checked {background:#62e9b5;border:2px solid #336555}
QScrollBar:vertical {width:9px;background:transparent;margin:0;}
QScrollBar:horizontal {height:9px;background:transparent;margin:0;}
QScrollBar::handle {border-radius:4px;background:#394353;min-height:28px;min-width:28px}
QScrollBar::handle:hover {background:#566578}
QScrollBar::add-line,QScrollBar::sub-line {width:0;height:0;}
QScrollBar::add-page,QScrollBar::sub-page{background:transparent}
QToolTip {color:#f1f5fa;background:#202733;border:1px solid #3b4655;padding:6px}
QFrame#rail {background:#13171e;border-right:1px solid #252b35;}
QLabel#brand {font-size:18px;font-weight:750;letter-spacing:-.4px;}
QLabel#device {font-size:14px;font-weight:650}
QLabel#version {font-size:12px;color:#8591a4}
QPushButton#nav {text-align:left;background:transparent;border:1px solid transparent;border-radius:10px;padding:12px 12px;color:#b1bbca;font-weight:550}
QPushButton#nav:hover {color:#e1e9f2;background:#202631}
QPushButton#nav:checked {color:#74f1c0;background:#1a3531;font-weight:650;border-color:#22453e}
QPushButton#nav:focus {border-color:#50786d}
QLabel#pageTitle {font-size:27px;font-weight:720;letter-spacing:-.55px;}
QLabel#live {font-size:13px;color:#87dfbe;}
QFrame#divider {background:#272e39;border:0;}
QLabel#hero {font-size:23px;font-weight:700;color:#f0fffa;letter-spacing:-.4px;}
QLabel#badge {font-size:12px;font-weight:650;border-radius:10px;padding:3px 10px;}
QLabel#heroDetail {font-size:14px;color:#aed0c7;}
QLabel#cardTitle {color:#dce4ef;font-size:14px;font-weight:600;}
QLabel#reading {font-size:27px;font-weight:680;letter-spacing:-.5px;}
QLabel#readingUnit {color:#b4bdcb;font-size:16px;font-weight:550;padding-top:7px;}
QLabel#small {font-size:12px;color:#9daabd;}
QLabel#dim {font-size:13px;color:#b0bbcb;}
QLabel#medium {font-size:14px;font-weight:600;}
QPushButton#route {color:#72e8bd;font-size:13px;border:1px solid transparent;background:transparent;padding:4px 6px;}
QPushButton#route:hover,QPushButton#square:hover {background:#233b37;}
QPushButton#route:focus,QPushButton#square:focus {border-color:#638d81;}
QPushButton#square {background:transparent;border:1px solid transparent;padding:4px;}
QProgressBar#usage {border:0;background:#303846;border-radius:3px;}
QProgressBar#usage::chunk {background:#62e2ba;border-radius:3px;}
QTableView#tasks {border:none;background:transparent;alternate-background-color:#1b222d;gridline-color:#2a313c;outline:0;}
QTableView#tasks::item {border-bottom:1px solid #242d38;padding:0 6px;}
QTableView#tasks::item:selected {background:#234339;color:white;}
QTableView#tasks QHeaderView {background:transparent;}
QTableView#tasks QHeaderView::section {background:#1d242f;color:#aebaca;font-size:12px;font-weight:600;border:0;padding:5px 7px;}
)");
}

namespace {
constexpr std::array<Icon,int(Group::Count)> symbols{
    Icon::Dashboard,Icon::Game,Icon::Pulse,Icon::Gauge,Icon::Water,Icon::Settings};
QFrame *line() {
    auto *rule=new QFrame;
    rule->setObjectName("divider");
    rule->setFixedHeight(1);
    return rule;
}
}
Shell::Shell() {
    setObjectName("center");
    auto *row=new QHBoxLayout(this);
    row->setContentsMargins(0,0,0,0);row->setSpacing(0);
    auto *rail=new QFrame;
    side_=rail;
    rail->setObjectName("rail");
    rail->setFixedWidth(208);
    row->addWidget(rail);
    auto *nav=new QVBoxLayout(rail);
    nav->setContentsMargins(13,23,13,16);
    nav->setSpacing(6);
    auto *brand=new QHBoxLayout;
    brand->setContentsMargins(5,0,0,0);
    brand->setSpacing(9);
    auto *mark=label({});
    mark->setPixmap(qApp->windowIcon().pixmap(QSize(37,37),devicePixelRatioF()));
    brand->addWidget(mark);
    brand->addWidget(logo_=label("XMG Thermik","brand"),1);
    nav->addLayout(brand);
    nav->addSpacing(26);
    auto *exclusive=new QButtonGroup(this);
    const std::array<QString,int(Group::Count)> names{"Dashboard",ui::tr("Gamer Modus","Gamer Mode"),
        ui::tr("Diagnose","Diagnostics"),"Benchmark","OASIS",ui::tr("Einstellungen","Settings")};
    bars_=new QStackedWidget;
    bars_->setFixedHeight(43);
    pages_=new QStackedWidget;
    for (int i=0;i<int(groups_.size());++i) {
        auto &g=groups_[i];
        g.name=names[i];
        if (i==int(Group::Settings)) {nav->addSpacing(7);nav->addWidget(line());nav->addSpacing(7);}
        g.button=new QPushButton("  "+g.name);
        g.button->setObjectName("nav");
        g.button->setAccessibleName(g.name);
        g.button->setToolTip(g.name);
        g.button->setCheckable(true);
        g.button->setCursor(Qt::PointingHandCursor);
        g.button->setIconSize(QSize(21,21));
        g.button->setFocusPolicy(Qt::TabFocus);
        QIcon navIcon=icon(symbols[i],QColor("#aab6c9"));
        navIcon.addPixmap(icon(symbols[i],QColor("#72efbf")).pixmap(64),QIcon::Normal,QIcon::On);
        g.button->setIcon(navIcon);
        exclusive->addButton(g.button,i);
        nav->addWidget(g.button);
        g.tabs=new QTabBar;
        g.tabs->setExpanding(false);
        g.tabs->setDrawBase(false);
        g.tabs->setUsesScrollButtons(true);
        g.tabs->setElideMode(Qt::ElideNone);
        g.tabs->setObjectName("groupTabs");
        bars_->addWidget(g.tabs);
        connect(g.tabs,&QTabBar::currentChanged,this,[this,i](int index){
            if (index>=0 && groups_[i].button->isChecked()) select(i);
        });
    }
    connect(exclusive,&QButtonGroup::idClicked,this,&Shell::select);
    nav->addStretch();
    device_=new QWidget;
    auto *model=new QVBoxLayout(device_);
    model->setContentsMargins(10,8,0,3);
    model->setSpacing(5);
    model->addWidget(symbol(Icon::Laptop,QColor("#86a0b7"),25));
    hardware_={label({},"device"),label({},"small"),label({},"small")};
    for (auto *line:hardware_) model->addWidget(line);
    setHost({});
    nav->addWidget(device_);
    nav->addSpacing(10);
    nav->addWidget(line());
    nav->addSpacing(6);
    nav->addWidget(version_=label("   Version " KTC_VERSION,"version"));
    auto *content=new QVBoxLayout;
    content->setContentsMargins(0,0,0,0);content->setSpacing(0);
    row->addLayout(content,1);
    actions_=new QHBoxLayout;
    actions_->setContentsMargins(27,18,27,6);
    actions_->setSpacing(13);
    actions_->addWidget(title_=label({},"pageTitle"));
    actions_->addStretch();
    actions_->addWidget(live_=label(ui::tr("Sensoren starten …","Starting sensors …"),"live"));
    content->addLayout(actions_);
    auto *barRow=new QHBoxLayout;
    barRow->setContentsMargins(18,0,18,0);
    barRow->addWidget(bars_);
    content->addLayout(barRow);
    content->addWidget(line());
    content->addWidget(pages_,1);
    state_=label({},"notice");
    state_->setWordWrap(true);
    state_->setContentsMargins(28,4,28,12);
    state_->hide();
    content->addWidget(state_);
}

void Shell::setHost(const QJsonObject &host) {
    const auto sku=host["sku"].toString();
    const auto model=sku=="XNE16A25"?QString("XMG NEO 16 A25"):sku.isEmpty()?host["board"].toString():sku;
    const auto cpu=host["cpu"].toString(),gpu=host["gpu"].toString();
    const auto show=[](QLabel *field,const QString &text,const QString &full) {
        field->setText(text.isEmpty()?QStringLiteral("—"):field->fontMetrics().elidedText(text,Qt::ElideRight,168));
        field->setToolTip(Qt::convertFromPlainText(full));
    };
    show(hardware_[0],model,model);
    show(hardware_[1],cpu=="AMD Ryzen 9 9955HX3D 16-Core Processor"?QString("Ryzen 9 9955HX3D"):cpu,cpu);
    show(hardware_[2],gpu=="NVIDIA GeForce RTX 5090 Laptop GPU"?QString("GeForce RTX 5090 Laptop"):gpu,gpu);
}

void Shell::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    const bool narrow=event->size().width()<1060;
    device_->setVisible(!narrow && event->size().height()>608);
    if (compact_==narrow) return;
    compact_=narrow;
    logo_->setVisible(!narrow);
    version_->setVisible(!narrow);
    side_->setFixedWidth(narrow?76:208);
    for (auto &g:groups_) g.button->setText(narrow?QString{}:"  "+g.name);
}

void Shell::add(Group group,const QString &key,const QString &title,QWidget *page) {
    auto *scroll=new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setObjectName(key);
    scroll->setWidgetResizable(true);
    auto *inset=new QWidget;
    auto *body=new QVBoxLayout(inset);
    body->setContentsMargins(26,18,26,22);
    body->addWidget(page);
    scroll->setWidget(inset);
    const int id=pages_->addWidget(scroll);
    auto *bar=groups_[int(group)].tabs;
    const QSignalBlocker block(bar);
    bar->setTabData(bar->addTab(title),id);
}
bool Shell::go(const QString &key) {
    for (int i=0;i<int(groups_.size());++i) {
        auto *bar=groups_[i].tabs;
        for (int tab=0;tab<bar->count();++tab) {
            if (pages_->widget(bar->tabData(tab).toInt())->objectName()!=key) continue;
            const QSignalBlocker block(bar);
            bar->setCurrentIndex(tab);
            select(i);
            return current()==key;
        }
    }
    return false;
}
void Shell::select(int index) {
    auto &g=groups_[index];
    if (g.tabs->currentIndex()<0) return;
    for (auto &group:groups_)
        if (group.button->hasFocus() && group.button!=g.button) g.button->setFocus(Qt::OtherFocusReason);
    g.button->setChecked(true);
    title_->setText(g.name);
    bars_->setCurrentIndex(index);
    bars_->setVisible(g.tabs->count()>1);
    pages_->setCurrentIndex(g.tabs->tabData(g.tabs->currentIndex()).toInt());
    emit changed();
}
QString Shell::current() const {
    return pages_->currentWidget()?pages_->currentWidget()->objectName():QString{};
}
void Shell::addAction(QWidget *action) {actions_->insertWidget(actions_->count()-1,action);}
void Shell::live(const QString &mode,const QString &time) {
    live_->setText(time.isEmpty()?ui::tr("Keine aktuellen Werte","No recent readings"):
        "●  Live     ·     "+mode+"     ·     "+time);
}
void Shell::message(const QString &message) {
    state_->setText(message);
    state_->setVisible(!message.isEmpty());
}
}
