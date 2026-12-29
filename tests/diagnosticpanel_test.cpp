#include "diagnosticpanel.hpp"
#include "logview.hpp"
#include "language.hpp"
#include <QComboBox>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QApplication>
#include <QKeyEvent>
#include <QImage>
#include <cassert>

namespace {
void logViewer() {
    using namespace ktc;
    using Topic=LogBuffer::Topic;
    const QJsonArray events{
        QJsonObject{{"source","journal"},{"kind","kernel_gpu"},{"raw","NVRM: Xid 31\nsecond line"},{"mono_us",1000}},
        QJsonObject{{"source","journal"},{"kind","kernel"},{"raw","amdgpu: reset"},{"mono_us",2000}},
        QJsonObject{{"source","journal"},{"kind","kernel_memory"},{"raw","oom-kill"},{"mono_us",2000}},
        QJsonObject{{"source","NVML"},{"kind","power"},{"message","GPU power cap"},{"mono_us",3000}},
        QJsonObject{{"source","PowerProfiles"},{"kind","profile"},{"message","balanced"},{"mono_us",3000}},
        QJsonObject{{"source","metrics"},{"field","amd_status"},{"kind","current"},{"message","EDC"},{"mono_us",3000}}
    };
    const QJsonObject row{{"mono_us",3000},{"time","2026-08-16T11:23:04.125Z"},{"events",events}};
    LogBuffer buffer;
    buffer.appendSample(row);
    assert(buffer.size()==events.size());
    assert(buffer.matching(Topic::Fedora,{}).size()==3);
    assert(buffer.matching(Topic::Nvidia,{}).size()==2);
    assert(buffer.matching(Topic::Amd,{}).size()==2);
    assert(buffer.matching(Topic::Energy,{}).size()==3);
    assert(buffer.matching(Topic::Marker,{}).isEmpty());
    const auto result=buffer.matching(Topic::Nvidia,"xID 31");
    assert(result.size()==1 && result.front().contains(".123") && !result.front().contains('\n'));
    LogView view;
    auto *topic=view.findChild<QComboBox*>("logTopic");
    auto *search=view.findChild<QLineEdit*>("logSearch");
    auto *text=view.findChild<QPlainTextEdit*>();
    assert(text && topic && search && text->isReadOnly());
    view.replace(buffer);
    topic->setCurrentIndex(topic->findData(int(Topic::Amd)));
    search->setText("eDc");
    assert(text->toPlainText().contains("EDC") && !text->toPlainText().contains("amdgpu"));
    topic->setCurrentIndex(topic->findData(int(Topic::Nvidia)));
    assert(text->toPlainText().isEmpty());
    search->clear();
    assert(text->blockCount()==2);
    view.replace({});
    assert(text->toPlainText().isEmpty());
    view.appendSample(row);
    assert(text->toPlainText().isEmpty());
    view.show();
    assert(text->blockCount()==2);
    view.appendSample(row);
    assert(text->blockCount()==4);
    topic->setCurrentIndex(topic->findData(int(Topic::Marker)));
    view.appendMessage("threshold",true);
    assert(text->toPlainText().contains("threshold"));
    for (int index=0;index<log_view::entryLimit;++index) buffer.appendMessage(QString::number(index));
    assert(buffer.size()==log_view::entryLimit && buffer.matching(Topic::Nvidia,{}).isEmpty());
    buffer.appendSample({{"events",QJsonArray{QJsonObject{{"source","journal"},
        {"raw",QString(log_view::excerptChars+1,'x')},{"truncated",true}}}}});
    assert(buffer.matching(Topic::Fedora,{}).front().endsWith("…   [gekürzt]"));
    ui::english=true;
    LogView english;
    assert(english.findChild<QLineEdit*>("logSearch")->placeholderText()=="Search messages");
    DiagnosticPanel charts;
    charts.setData({QJsonObject{{"mono_us",1000},{"gpu_w",11.5}}});
    assert(charts.accessibleDescription().contains("Power CPU · GPU 11.5 W"));
    ui::english=false;
}
QJsonObject sample(int index) {
    QJsonArray cores;
    for (int i=0;i<32;++i) cores.append(i==2?QJsonValue():QJsonValue(4000+i+index));
    return {{"mono_us",index*1000000},{"segment",0},{"boot_id","test"},{"session_id","a"},
        {"cpu_mhz",4000},{"gpu_mhz",2100},{"gpu_c",55},{"cpu_c",64},{"cpu_w",42},
        {"gpu_w",98},{"ccd1_c",62},{"ccd2_c",60},{"core_mhz",cores}};
}
void press(QWidget &widget,Qt::Key key) {
    QKeyEvent event(QEvent::KeyPress,key,Qt::NoModifier);
    QApplication::sendEvent(&widget,&event);
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    logViewer();
    ktc::DiagnosticPanel panel;
    panel.resize(760,400);
    panel.show();
    panel.setData({});
    assert(panel.accessibleDescription().contains("Warte"));
    panel.setData({sample(1),sample(2)});
    assert(panel.accessibleDescription().contains("CPU 31 4033 MHz"));
    assert(!panel.accessibleDescription().contains("CPU 2 "));
    press(panel,Qt::Key_Left);
    assert(panel.accessibleDescription().contains("CPU 31 4032 MHz"));
    assert(panel.accessibleDescription().contains("CCD1 62,0"));
    assert(panel.accessibleDescription().contains("GPU 98,0 W"));
    QImage image(panel.size(),QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    panel.render(&image);
    assert(image.pixelColor(20,20).alpha()>0);
    press(panel,Qt::Key_End);
    auto stale=sample(3);
    stale["quality"]=QJsonObject{{"gpu_w",QJsonObject{{"state","stale"}}}};
    stale.remove("core_mhz");
    panel.push(stale);
    assert(!panel.accessibleDescription().contains("GPU 98,0 W"));
    assert(!panel.accessibleDescription().contains("CPU 31 "));
    auto idle=sample(4);
    idle.remove("core_mhz");
    idle["core_pct"]=QJsonArray{0,12.5,QJsonValue(),101,-1};
    panel.push(idle);
    assert(panel.accessibleDescription().contains("CPU 0 Last 0,0 %"));
    assert(panel.accessibleDescription().contains("CPU 1 Last 12,5 %"));
    for (int i=2;i<=4;++i) assert(!panel.accessibleDescription().contains(QString("CPU %1 Last").arg(i)));
    assert(!panel.accessibleDescription().contains("CPU 0 0 MHz"));
    panel.render(&image);
    panel.push(sample(125));
    press(panel,Qt::Key_Home);
    assert(panel.accessibleDescription().contains("CPU 31 4156 MHz"));
    panel.push(sample(1));
    press(panel,Qt::Key_End);
    assert(panel.accessibleDescription().contains("CPU 31 4032 MHz"));
    const auto description=panel.accessibleDescription();
    panel.hide();
    panel.push(sample(2));
    panel.push(sample(3));
    assert(panel.accessibleDescription()==description);
    panel.show();
    assert(panel.accessibleDescription().contains("CPU 31 4034 MHz"));
    press(panel,Qt::Key_Left);
    assert(panel.accessibleDescription().contains("CPU 31 4033 MHz"));
    press(panel,Qt::Key_End);
    panel.showMinimized();
    panel.push(sample(4));
    assert(panel.accessibleDescription().contains("CPU 31 4034 MHz"));
    panel.showNormal();
    QApplication::processEvents();
    assert(panel.accessibleDescription().contains("CPU 31 4035 MHz"));
}
