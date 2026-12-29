#include "recording.hpp"
#include <cassert>
#include <QJsonDocument>
#include <QFile>
#include <QTemporaryDir>
#include <QCoreApplication>

namespace {
void budgetAndExport() {
    QTemporaryDir tmp;
    assert(tmp.isValid());
    const QJsonObject first{{"seq",1},{"note","Lüfter / 温度"},{"values",QJsonArray{1,2,3}}};
    const QJsonObject second{{"seq",2},{"profile","balanced"},{"other",true}};
    const auto encode=[](const QJsonObject &row) {
        return QJsonDocument(row).toJson(QJsonDocument::Compact)+'\n';
    };
    const auto bytes=encode(first).size()+encode(second).size();
    ktc::Recording exact(bytes);
    assert(exact.start([]{return true;}));
    assert(exact.append(first) && exact.active());
    assert(exact.append(second) && !exact.active());
    assert(exact.rows().bytes()==bytes && exact.unsaved());
    const auto snapshot=exact.rows();
    assert(exact.start([]{return true;}));
    assert(exact.rows().bytes()==0 && snapshot.size()==2);

    ktc::Recording shortBuffer(bytes-1);
    assert(shortBuffer.start([]{return true;}));
    assert(shortBuffer.append(first));
    assert(!shortBuffer.append(second) && !shortBuffer.active());
    assert(shortBuffer.unsaved() && shortBuffer.rows().size()==1);
    assert(shortBuffer.rows().bytes()==encode(first).size());
    ktc::Recording tooSmall(1);
    assert(tooSmall.start([]{return true;}));
    assert(!tooSmall.append(first) && !tooSmall.active() && !tooSmall.unsaved());
    assert(!exact.append({{"payload",QString(ktc::maxRowBytes,'a')}}));

    for (const auto *suffix:{".csv",".jsonl"}) {
        const auto compact=tmp.filePath(QString("packed")+suffix);
        const auto plain=tmp.filePath(QString("plain")+suffix);
        QString error;
        assert(snapshot.save(compact,error));
        assert(!snapshot.save(compact,error));
        assert(ktc::saveSamples({first,second},plain,error));
        QFile a(compact),b(plain);
        assert(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly));
        assert(a.readAll()==b.readAll());
    }
}

void statistics() {
    ktc::SampleStatistics stats;
    const auto field=[](const QString &unit, const QString &state="valid") {
        return QJsonObject{{"state",state},{"source","fixture"},{"unit",unit},{"age_ms",0},{"mono_us",1}};
    };
    const QJsonObject quality{{"cpu_mhz",field("MHz")},{"gpu_w",field("W","stale")},
                              {"fans.A",field("rpm")},{"gpu_thermal",field("bool")}};
    const QJsonObject fans{{"A",3150},{"B",0}};
    for (int i=0;i<ktc::maxSamples;++i)
        stats.push({{"schema",1},{"mono_us",1},{"cpu_mhz",i%2 ? 600 : 4200},{"gpu_w",95},{"gpu_thermal",i==0},
                    {"fans",fans},{"quality",quality}});
    const auto result=std::move(stats).finish();
    assert(result["cpu_mhz"]["count"]==ktc::maxSamples);
    assert(result["cpu_mhz"]["median"]==2400 && result["cpu_mhz"]["p95"]==4200);
    assert(result["cpu_below_1ghz_samples"]==ktc::maxSamples/2);
    assert(result["gpu_thermal_samples"]==1 && !result.contains("gpu_w"));
    assert(result["fans"]["A"]["count"]==ktc::maxSamples && !result["fans"].toObject().contains("B"));
}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    budgetAndExport();
    statistics();
    for (const auto count:{1,ktc::maxSamples}) {
        ktc::Recording recording;
        assert(recording.start([]{return false;}));
        for (int i=0;i<count;++i) assert(recording.append({{"seq",i+1}}));
        assert(recording.active()==(count<ktc::maxSamples));
        recording.stop();
        const auto previous=recording.rows();
        assert(!recording.start([&]{
            assert(!recording.active() && recording.confirming());
            assert(!recording.start([]{assert(false);return true;}));
            assert(!recording.append({{"seq",count+1}}));
            return false;
        }));
        assert(recording.unsaved() && recording.rows()==previous);
        assert(recording.start([]{return true;}));
        assert(recording.rows().empty() && !recording.unsaved());
        assert(recording.append({{"seq",1}}));
        recording.stop();
        recording.exported();
        assert(!recording.unsaved());
    }
}
