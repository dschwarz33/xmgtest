#include "frames.hpp"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <cassert>

namespace {
using namespace ktc;
Capture recording() {
    Capture result;
    for (int i=1;i<=4;++i) {
        const auto at=i*usPerSecond;
        auto row=makeSample({{"cpu_c",69.5},{"cpu_mhz",4050},{"gpu_c",60},
            {"fans",QJsonObject{}},{"extra",QJsonObject{}},{"events",QJsonArray{}},
            {"schema",telemetrySchema},{"boot_id","boot"},{"session_id","session"},
            {"segment",0},{"seq",i},{"mono_us",at},{"begin_us",at}},"balanced",i*millisecondsPerSecond);
        QJsonObject q;
        for (const auto &key:{"cpu_c","gpu_c","cpu_mhz","profile"})
            q[key]=QJsonObject{{"state","valid"},{"unit",expectedUnit(key)},
                {"source","fixture"},{"mono_us",at},{"age_ms",0}};
        row["quality"]=q;
        result.rows.push_back(row);
    }
    return result;
}
void put(const QString &path,const QByteArray &csv) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly|QIODevice::Truncate) || f.write(csv)!=csv.size()) qFatal("CSV fixture");
}
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir dir;
    assert(dir.isValid());
    const auto path=dir.filePath("frames.csv");
    const auto header=QByteArray("fps,frametime,elapsed\r\n");
    put(path,"os,cpu,gpu\nLinux,AMD,NVIDIA\n"+header+
             "100,10,1000000\n50,20,500000000\n100,10,500000001\n40,25,600000000\n30,33.33,2800000000\n");
    auto x=recording();
    const auto input=x;
    const auto report=attachFrames(x,path,500);
    assert(report["ok"]==true && report["mangohud"]["matched"]==4);
    assert(report["mangohud"]["p50_ms"]==10 && report["mangohud"]["p95_ms"]==25);
    assert(report["mangohud"]["p99_ms"]==25 && report["mangohud"]["over_33_3_ms"]==0);
    assert(x.rows[0]["mango_count"].isNull());
    assert(x.rows[1]["mango_count"]==2 && x.rows[1]["mango_peak_ms"]==20);
    assert(x.rows[1]["mango_mean_ms"]==15 && x.rows[2]["mango_count"]==2);
    assert(x.rows[2]["mango_peak_ms"]==25 && x.rows[3]["mango_count"].isNull());
    const auto quality=x.rows[2].value("quality").toObject();
    assert(quality["mango_peak_ms"]["mono_us"]==2100000);
    assert(quality["mango_peak_ms"]["age_ms"]==900);
    assert(!attachFrames(x,path,0).value("ok").toBool());
    auto negative=recording();
    assert(attachFrames(negative,path,-500).value("mangohud")["matched"]==3);
    assert(negative.rows[1]["mango_count"]==2 && negative.rows[3]["mango_count"]==1);
    const auto before=dir.filePath("before");
    const auto output=dir.filePath("after");
    assert(saveBundle(input.rows,input.host,before).isEmpty());
    assert(importFrames(before,path,500,output).value("ok").toBool());
    assert(!importFrames(before,path,500,output).value("ok").toBool());
    auto restored=replay(output);
    assert(restored.error.isEmpty() && restored.rows[1]["mango_count"]==2);
    assert(restored.host.value("mangohud")["alignment"]=="manual");
    assert(restored.host.value("mangohud")["p50_ms"]==10);
    assert(!replay(before).rows[1].contains("mango_count"));

    // The streamed comparison and CLI must use identical bins, quality and
    // metadata. Saving does not re-read a potentially changed MangoHud file.
    const auto skip=[](const QJsonObject &){};
    const auto source=scanCapture(before,skip);
    const auto alignment=mapFrames(before,source.fingerprint,path,500);
    assert(alignment.result==report && alignment.intervals.size()==input.rows.size());
    assert(alignment.intervals[1].count==2 && alignment.intervals[1].peak==20);
    const auto copy=dir.filePath("comparison");
    assert(saveFrameCopy(before,source.fingerprint,&alignment,copy).isEmpty());
    const auto exported=replay(copy);
    assert(exported.rows==restored.rows && exported.host==restored.host);
    assert(!saveFrameCopy(before,source.fingerprint,&alignment,copy).isEmpty());
    const auto outputInfo=scanCapture(output,skip);
    assert(!mapFrames(output,outputInfo.fingerprint,path,0).result.value("ok").toBool());
    const auto recopy=dir.filePath("existing-frames");
    assert(saveFrameCopy(output,outputInfo.fingerprint,nullptr,recopy).isEmpty());
    assert(replay(recopy).rows==restored.rows);

    // Replacing a valid source with different but well-formed data must
    // leave both the displayed track and the export destination intact.
    const auto blocked=dir.filePath("blocked");
    assert(!saveFrameCopy(output,outputInfo.fingerprint,&alignment,blocked).isEmpty());
    auto other=input;
    other.rows[1]["cpu_c"]=71;
    const auto changed=dir.filePath("changed");
    assert(saveBundle(other.rows,other.host,changed).isEmpty());
    assert(!mapFrames(changed,source.fingerprint,path,500).result.value("ok").toBool());
    assert(!saveFrameCopy(changed,source.fingerprint,&alignment,blocked).isEmpty());
    assert(!saveFrameCopy(before,{},&alignment,blocked).isEmpty());
    assert(QFile::remove(before+"/samples.jsonl"));
    assert(!saveFrameCopy(before,source.fingerprint,&alignment,blocked).isEmpty());
    assert(!QFileInfo::exists(blocked));
    auto reject=[&](Capture capture,qint64 offset=0) {
        const auto rows=capture.rows;
        const auto host=capture.host;
        assert(!attachFrames(capture,path,offset).value("ok").toBool());
        assert(capture.rows==rows && capture.host==host);
    };
    reject(input,5000);
    reject(input,maxFrameOffsetMs+1LL);
    auto broken=input;
    broken.rows[1]["segment"]=1;
    reject(broken);
    broken=input;
    broken.rows[1]["session_id"]="other";
    reject(broken);
    put(path,"Average FPS,Average Frame Time\n42,23\n");
    reject(input);
    for (const QByteArray suffix:{"50,20,1\n60,17,1\n","20,50,42\n20,50,1\n",
          "20,nan,400\n","20,-1,1\n","20,42,18446744073709551610\n",
          "20,10,400\n20,100,broken\n","20,10\n"}) {
        put(path,header+suffix);
        reject(input);
    }
    put(path,header+"60,16,3200000\n");
    auto missing=input;
    missing.rows[1]["seq"]=4;
    reject(missing);
    // Descending values in a single interval. The 100th point exceeds the P99.
    QByteArray csv=header;
    for (int i=0;i<100;++i)
        csv+="100,"+QByteArray::number(100-i)+","+QByteArray::number((i+1)*1000000)+"\n";
    put(path,csv);
    auto ranked=input;
    auto stats=attachFrames(ranked,path,0).value("mangohud").toObject();
    assert(stats["percentile_method"]=="nearest_rank" && stats["matched"]==100 && stats["intervals"]==1);
    assert(stats["p50_ms"]==50 && stats["p95_ms"]==95 && stats["p99_ms"]==99);
    assert(stats["over_33_3_ms"]==67);
    put(path,header+"30,33.3,10\n30,33.3001,20\n30,100,3000000001\n");
    auto edge=input;
    stats=attachFrames(edge,path,0).value("mangohud").toObject();
    assert(stats["over_33_3_ms"]==1 && stats["matched"]==2);
    assert(stats["p50_ms"]==33.3 && stats["p99_ms"]==33.3001);
    auto single=input;
    put(path,header+"30,33.3,1\n");
    stats=attachFrames(single,path,0).value("mangohud").toObject();
    assert(stats["p50_ms"]==33.3 && stats["p95_ms"]==33.3 && stats["p99_ms"]==33.3);
    assert(stats["over_33_3_ms"]==0 && stats["matched"]==1);
    put(path,header+"30,0,1\n");
    reject(input);
}
