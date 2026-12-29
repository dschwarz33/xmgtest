#include "records.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <array>
#include <barrier>
#include <cassert>
#include <thread>

namespace {
using ktc::Samples;

QByteArray contents(const QString &path) {
    QFile f(path);
    assert(f.open(QIODevice::ReadOnly));
    return f.readAll();
}

void statistics() {
    const auto absent = ktc::summary({});
    assert(absent["cpu_below_1ghz_samples"].isNull());
    assert(absent["gpu_thermal_samples"].isNull());
    const auto missing = ktc::summary({{{"gpu_c", QJsonValue::Null}, {"cpu_mhz", QJsonValue::Null},
                                       {"gpu_thermal", QJsonValue::Null}}});
    assert(!missing.contains("gpu_c"));
    assert(missing["cpu_below_1ghz_samples"].isNull());
    assert(missing["gpu_thermal_samples"].isNull());

    const Samples samples{
        {{"gpu_w",100}, {"gpu_pct",0}, {"cpu_mhz",ktc::lowClockMHz}, {"gpu_thermal",false}},
        {{"gpu_w",40}, {"gpu_pct",80}, {"cpu_mhz",605}, {"gpu_thermal",true}},
        {{"gpu_w",QJsonValue::Null}, {"gpu_pct",10}, {"cpu_mhz",4000}},
        {{"gpu_w","bad"}, {"gpu_thermal",QJsonValue::Null}}
    };
    const auto stats = ktc::summary(samples);
    const auto watts = stats["gpu_w"].toObject();
    assert(watts["count"] == 2);
    assert(watts["min"] == 40 && watts["max"] == 100);
    assert(watts["mean"] == 70 && watts["median"] == 70 && watts["p95"] == 100);
    assert(stats["gpu_pct"].toObject()["min"] == 0);
    assert(stats["gpu_pct"].toObject()["median"] == 10);
    assert(stats["cpu_below_1ghz_samples"] == 1 && stats["gpu_thermal_samples"] == 1);
    const auto normal = ktc::summary({samples.front()});
    assert(normal["cpu_below_1ghz_samples"] == 0 && normal["gpu_thermal_samples"] == 0);
}

void exports(const QDir &dir) {
    const auto first = ktc::makeSample({{"cpu_c",85.375},{"fans",QJsonObject{}},
                                        {"gpu_w",QJsonValue::Null}}, {}, 500);
    const auto second = ktc::makeSample({{"gpu_w",95.5},{"fans",QJsonObject{{"Fan A",0}}},
                                         {"extra",QJsonObject{{"NVMe",46}}}}, "balanced", 1000);
    assert(first["time"].toString().endsWith('Z'));
    assert(QDateTime::fromString(first["time"].toString(), Qt::ISODateWithMs).isValid());
    assert(first["profile"].isNull() && first["elapsed_ms"] == 500);
    assert(second["profile"] == "balanced" && second["elapsed_ms"] == 1000);
    const Samples rows{first,second};
    QString error;
    const auto json = dir.filePath("data.jsonl");
    assert(!ktc::saveSamples({},json,error) && !QFile::exists(json));
    assert(!ktc::saveSamples(rows,dir.filePath("data.txt"),error));
    assert(!ktc::saveSamples(rows,dir.filePath("missing/data.csv"),error));
    assert(ktc::saveSamples(rows,json,error));
    ktc::PackedSamples packed;
    assert(!packed.append({{"payload",QString(ktc::maxRowBytes,'x')}}));
    assert(packed.bytes()==0 && packed.empty());
    const auto original = contents(json);
    const auto lines = original.trimmed().split('\n');
    assert(lines.size()==2);
    assert(QJsonDocument::fromJson(lines[0]).object()==first);
    assert(QJsonDocument::fromJson(lines[1]).object()==second);
    assert(!ktc::saveSamples({second},json,error) && contents(json)==original);
    const auto link = dir.filePath("link.jsonl");
    assert(QFile::link(json,link));
    assert(!ktc::saveSamples({second},link,error) && contents(json)==original);
    const auto dangling = dir.filePath("dangling.jsonl");
    const auto missing = dir.filePath("missing-target");
    assert(QFile::link(missing,dangling));
    assert(!ktc::saveSamples({second},dangling,error) && !QFile::exists(missing));

    const auto csv = dir.filePath("temps.CSV");
    auto csvRows = rows;
    csvRows.back()["profile"] = "=test;\"a\"";
    assert(ktc::saveSamples(csvRows,csv,error));
    const auto table = contents(csv).trimmed().split('\n');
    assert(table.size()==3);
    assert(table[0]=="time;elapsed_ms;profile;cpu_c;extra;fans;gpu_w");
    assert(table[1].contains(";500;;85,375;;\"{}\";"));
    assert(table[2].contains("\"'=test;\"\"a\"\"\""));
    assert(table[2].contains("\"{\"\"Fan A\"\":0}\";95,5"));
}

// Publish two different payloads at the same path. Only a whole winning batch may appear.
void concurrentExport(const QDir &dir) {
    constexpr int writers=2;
    constexpr int rowsPerWriter=400;
    constexpr int fieldSize=512;
    const auto path=dir.filePath("contest.jsonl");
    std::barrier start(writers);
    std::array<bool,writers> won{};
    const auto run=[&](int index) {
        const QJsonObject sample{{"source",index},{"payload",QString(fieldSize,'x')}};
        const Samples batch(rowsPerWriter,sample);
        QString error;
        start.arrive_and_wait();
        won[index]=ktc::saveSamples(batch,path,error);
    };
    {
        std::jthread a(run,0);
        std::jthread b(run,1);
    }
    assert(won[0]!=won[1]);
    const int winner=won[0]?0:1;
    const auto rows=contents(path).trimmed().split('\n');
    assert(rows.size()==rowsPerWriter);
    for (const auto &line:rows) {
        const auto obj=QJsonDocument::fromJson(line).object();
        assert(obj["source"].toInt(-1)==winner);
        assert(obj["payload"].toString().size()==fieldSize);
    }
    assert(dir.entryList({".ktc-*"}, QDir::Files | QDir::Hidden).isEmpty());
}
}

int main(int argc, char **argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir temp;
    assert(temp.isValid());
    statistics();
    const QDir dir(temp.path());
    exports(dir);
    concurrentExport(dir);
}
