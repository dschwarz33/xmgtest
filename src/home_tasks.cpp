#include "home_tasks.hpp"
#include "language.hpp"
#include <QHeaderView>
#include <QIcon>
#include <QKeyEvent>
#include <QPainter>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QTextDocument>
#include <QLocale>
#include <algorithm>
#include <array>
#include <limits>

namespace ktc::home {
namespace {
enum Column { Name, Cpu, Resident, Download, Upload, Read, Write, Pid, Count };
enum Branch { Plain, Child, Closed, Open };
class TaskName final:public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *p,const QStyleOptionViewItem &option,const QModelIndex &index) const override {
        const auto branch=index.data(Qt::UserRole).toInt();
        auto item=option;
        item.rect.adjust(branch==Child?44:21,0,0,0);
        if (option.state&QStyle::State_Selected) p->fillRect(option.rect,QColor("#234339"));
        QStyledItemDelegate::paint(p,item,index);
        if (branch!=Open && branch!=Closed) return;
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(QPen(QColor("#74e8c1"),1.8,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        p->translate(option.rect.left()+13,option.rect.center().y());
        if (branch==Open) p->rotate(90);
        p->drawPolyline(QPolygonF{{-2,-4},{2,0},{-2,4}});
        p->restore();
    }
};
// Give the name column the unused space. CPU and PID do not need as much
// room as transfer rates, especially when sort arrows are visible.
class TaskTable final:public QTableView {
    void keyPressEvent(QKeyEvent *event) override {
        const auto cell=currentIndex();
        const auto branch=cell.siblingAtColumn(Name).data(Qt::UserRole).toInt();
        if ((branch==Open && event->key()==Qt::Key_Left) ||
            (branch==Closed && event->key()==Qt::Key_Right) ||
            (branch>=Closed && event->key()==Qt::Key_Space)) {
            static_cast<Tasks *>(model())->toggle(cell.row());
            return;
        }
        QTableView::keyPressEvent(event);
    }
    void resizeEvent(QResizeEvent *event) override {
        QTableView::resizeEvent(event);
        auto *h=horizontalHeader();
        const auto available=viewport()->width();
        const auto width=std::clamp((available-90-(h->count()==Count?74:0))/7,93,163);
        for (int col=Resident;col<=Write;++col) h->resizeSection(col,width);
    }
};
std::optional<double> metric(const Row &r,int field) {
    switch (field) {
    case Cpu:return r.cpu;
    case Resident:return r.resident;
    case Download:return r.download;
    case Upload:return r.upload;
    case Read:return r.read;
    case Write:return r.write;
    case Pid:return double(r.pid);
    default:return {};
    }
}
QString hint(int field) {
    switch (field) {
    case Cpu:return ui::tr("Anteil an der gesamten CPU-Kapazität","Share of total CPU capacity");
    case Resident:return ui::tr("Physisch belegter Speicher (RSS), inklusive geteilter Seiten","Resident memory (RSS), including shared pages");
    case Download:case Upload:
        return ui::tr("Nur durchgehend zuordenbare TCP-Verbindungen. Upload zählt bestätigte Bytes. UDP ist nicht enthalten.",
                      "Only continuously attributable TCP connections. Upload counts acknowledged bytes. Excludes UDP.");
    case Read:case Write:return ui::tr("Datenträger-I/O laut Linux-Prozesszählern","Disk I/O from Linux process counters");
    default:return {};
    }
}
QIcon avatar(const QString &name) {
    // Use a local monogram for unknown applications. Never interpret a task
    // name as an arbitrary theme path or look it up on the network.
    static const QHash<QString,QString> known{{"firefox","firefox"},{"steam","steam"},{"dolphin","org.kde.dolphin"},
        {"konsole","org.kde.konsole"},{"plasmashell","plasmashell"},{"chromium","chromium"},
        {"discord","discord"},{"code","code"},{"blender","blender"},{"xmg-thermik","keytempcontrol"}};
    const auto key=known.value(name.toLower());
    if (!key.isEmpty()) {
        const auto themed=QIcon::fromTheme(key);
        if (!themed.isNull()) return themed;
    }
    const std::array<QColor,5> colors{QColor("#79daba"),QColor("#9ebeff"),QColor("#f5ba88"),QColor("#c4a4fd"),QColor("#93ddec")};
    const auto ink=colors[name.front().unicode()%colors.size()];
    QPixmap pic(48,48);
    pic.fill(Qt::transparent);
    QPainter p(&pic);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(ink.red(),ink.green(),ink.blue(),43));
    p.drawRoundedRect(pic.rect(),12,12);
    p.setPen(ink);
    auto font=p.font();
    font.setPixelSize(28);font.setBold(true);
    p.setFont(font);
    p.drawText(pic.rect(),Qt::AlignCenter,name.left(1).toUpper());
    p.end();
    return QIcon(pic);
}
}
QString transfer(double bytes) {
    const std::array<const char*,4> units{"B/s","kB/s","MB/s","GB/s"};
    size_t i=0;
    while (bytes>=limits::decimal && i+1<units.size()) {bytes/=limits::decimal;++i;}
    return QLocale().toString(bytes,'f',i && bytes<100?1:0)+" "+units[i];
}
void Tasks::refresh(QList<Row> rows) {rows_=std::move(rows);rebuild();}
int Tasks::rowCount(const QModelIndex &parent) const {return parent.isValid()?0:int(visible_.size());}
int Tasks::columnCount(const QModelIndex &parent) const {return parent.isValid()?0:compact_?Pid:Count;}
QVariant Tasks::headerData(int section,Qt::Orientation orientation,int role) const {
    if (orientation!=Qt::Horizontal || section<0 || section>=columnCount()) return {};
    if (role==Qt::ToolTipRole) return hint(section);
    if (role==Qt::TextAlignmentRole) return int(Qt::AlignVCenter|(section?Qt::AlignRight:Qt::AlignLeft));
    if (role!=Qt::DisplayRole) return {};
    const std::array<QString,Count> names{ui::tr("Name","Name"),"CPU",ui::tr("Speicher","Memory"),"Download",
        "Upload",ui::tr("Lesen","Read"),ui::tr("Schreiben","Write"),"PID"};
    if (!compact_ && section==column_)
        return names[section]+(order_==Qt::AscendingOrder?" ↑":" ↓");
    return names[section];
}
QVariant Tasks::data(const QModelIndex &index,int role) const {
    if (!index.isValid() || index.row()>=rowCount() || index.column()>=columnCount()) return {};
    const auto &r=visible_[index.row()];
    const int col=index.column();
    if (role==Qt::UserRole && !compact_ && col==Name)
        return int(r.members>1?(expanded_.contains(r.name)?Open:Closed):groups_.contains(r.name)?Child:Plain);
    if (role==Qt::TextAlignmentRole) return int(Qt::AlignVCenter|(col?Qt::AlignRight:Qt::AlignLeft));
    if (role==Qt::ToolTipRole) {
        if (col!=Name) return hint(col);
        const auto detail=r.members==1?"PID "+QString::number(r.pid):
            ui::tr("%1 gleichnamige Prozesse","%1 processes with the same name").arg(r.members);
        return Qt::convertFromPlainText(r.name+"   ·   "+detail);
    }
    if (role==Qt::DecorationRole && col==Name) return avatar(r.name);
    if (role==Qt::ForegroundRole) return QColor(col==Name?"#edf1f7":col==Cpu?"#83e3c2":"#bdc9da");
    if (role!=Qt::DisplayRole) return {};
    if (col==Name) return r.members>1?r.name+" ("+QString::number(r.members)+")":r.name;
    if (col==Pid) return r.members>1?QStringLiteral("—"):QString::number(r.pid);
    const auto v=metric(r,col);
    if (!v) return QStringLiteral("—");
    if (col==Cpu) return QLocale().toString(*v,'f',1)+" %";
    if (col==Resident) {
        if (*v<0 || *v>=double(std::numeric_limits<qint64>::max())) return QStringLiteral("—");
        return QLocale().formattedDataSize(qint64(*v),1);
    }
    return transfer(*v);
}
void Tasks::filter(const QString &term) {term_=term.trimmed();rebuild();}
void Tasks::sort(int col,Qt::SortOrder order) {
    if (col<0 || col>=columnCount()) return;
    column_=col;order_=order;rebuild();
}
QList<Target> Tasks::selection() const {
    if (!table_) return {};
    const auto selected=table_->selectionModel()->selectedRows();
    return selected.size()==1?targets(selected.front().row()):QList<Target>{};
}
QList<Target> Tasks::targets(int row) const {
    if (row<0 || row>=rowCount()) return {};
    const auto &item=visible_.at(row);
    if (item.members==1) return {{item.pid,item.birth,item.name}};
    QList<Target> result;
    for (const auto &task:groups_.value(item.name))
        result.append({task.pid,task.birth,task.name});
    std::sort(result.begin(),result.end(),[](const auto &a,const auto &b){return a.pid<b.pid;});
    return result;
}
void Tasks::toggle(int row) {
    if (compact_ || row<0 || row>=rowCount() || visible_.at(row).members==1) return;
    const auto name=visible_.at(row).name;
    if (!expanded_.remove(name)) expanded_.insert(name);
    rebuild();
}
void Tasks::rebuild() {
    const auto selected=selection();
    const int scroll=table_?table_->verticalScrollBar()->value():0;
    beginResetModel();
    visible_.clear();
    groups_.clear();
    matches_=0;
    QHash<QString,qsizetype> groups;
    const auto sum=[](auto &total,const auto &next) {
        if (total && next) *total+=*next;
        else total.reset();
    };
    for (const auto &row:std::as_const(rows_)) {
        // A PID-only match must never select hidden siblings.
        if (!row.name.contains(term_,Qt::CaseInsensitive)) {
            if (!QString::number(row.pid).contains(term_)) continue;
        } else {
            const auto group=groups.constFind(row.name);
            if (group!=groups.cend()) {
                auto &total=visible_[group.value()];
                if (!compact_) {
                    if (total.members==1) groups_[row.name].append(total);
                    groups_[row.name].append(row);
                }
                total.pid=std::min(total.pid,row.pid);
                ++total.members;
                total.resident+=row.resident;
                sum(total.cpu,row.cpu);
                if (total.noTcp) {
                    total.download=row.download;
                    total.upload=row.upload;
                    total.noTcp=row.noTcp;
                } else if (!row.noTcp) {
                    sum(total.download,row.download);
                    sum(total.upload,row.upload);
                }
                sum(total.read,row.read);
                sum(total.write,row.write);
                ++matches_;
                continue;
            }
            groups.insert(row.name,visible_.size());
        }
        visible_.append(row);
        ++matches_;
    }
    const auto compare=[this](const Row &a,const Row &b){
        if (column_==Name) {
            const auto comp=a.name.compare(b.name,Qt::CaseInsensitive);
            if (comp) return order_==Qt::AscendingOrder?comp<0:comp>0;
        } else {
            const auto left=metric(a,column_),right=metric(b,column_);
            if (bool(left)!=bool(right)) return bool(left);
            if (left!=right) return order_==Qt::AscendingOrder?left<right:left>right;
        }
        if (a.resident!=b.resident) return a.resident>b.resident;
        return a.pid<b.pid;
    };
    if (compact_ && visible_.size()>limits::topRows) {
        std::partial_sort(visible_.begin(),visible_.begin()+limits::topRows,visible_.end(),compare);
        visible_.resize(limits::topRows);
    } else std::sort(visible_.begin(),visible_.end(),compare);
    if (!compact_) {
        if (term_.isEmpty()) expanded_.removeIf([this](const auto &name){return !groups_.contains(name);});
        if (!expanded_.isEmpty()) {
            QList<Row> flat;
            for (const auto &item:std::as_const(visible_)) {
                flat.append(item);
                if (item.members>1 && expanded_.contains(item.name)) {
                    auto &children=groups_[item.name];
                    std::sort(children.begin(),children.end(),compare);
                    flat.append(children);
                }
            }
            visible_=std::move(flat);
        }
    }
    endResetModel();
    if (!table_) return;
    // Keep selection only when the exact original identities are still visible.
    if (!selected.isEmpty()) {
        for (int i=0;i<rowCount();++i) {
            if (visible_.at(i).name==selected.first().name && targets(i)==selected) {
                table_->selectRow(i);
                break;
            }
        }
    }
    table_->verticalScrollBar()->setValue(scroll);
}
QTableView *Tasks::table() {
    auto *view=new TaskTable;
    view->setObjectName("tasks");
    view->setAccessibleName(compact_?ui::tr("Aktive Programme","Active programs"):ui::tr("Prozesse","Processes"));
    view->setModel(this);
    view->setShowGrid(false);
    view->setFrameShape(QFrame::NoFrame);
    view->setWordWrap(false);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(compact_?QAbstractItemView::NoSelection:QAbstractItemView::SingleSelection);
    view->verticalHeader()->hide();
    view->verticalHeader()->setDefaultSectionSize(34);
    view->setIconSize(QSize(20,20));
    auto *h=view->horizontalHeader();
    h->setHighlightSections(false);
    h->setFixedHeight(31);
    h->setMinimumSectionSize(66);
    h->setSectionResizeMode(QHeaderView::Fixed);
    h->setSectionResizeMode(Name,QHeaderView::Stretch);
    h->resizeSection(Cpu,90);
    if (!compact_) h->resizeSection(Pid,74);
    view->setMinimumWidth(compact_?720:800);
    if (compact_) {
        view->setFixedHeight(h->height()+limits::topRows*view->verticalHeader()->defaultSectionSize());
        view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    } else {
        table_=view;
        view->setItemDelegateForColumn(Name,new TaskName(view));
        connect(view,&QTableView::clicked,this,[this](const QModelIndex &cell){
            if (cell.column()==Name) toggle(cell.row());
        });
        view->setSortingEnabled(true);
        view->sortByColumn(Cpu,Qt::DescendingOrder);
        // Draw the arrow as part of the header label so the style cannot
        // overlap right-aligned text with its own indicator.
        h->setSortIndicatorShown(false);
        view->setMinimumHeight(285);
    }
    return view;
}
}
