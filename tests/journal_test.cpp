#include "journal.hpp"

#include <QCoreApplication>
#include <cassert>
#include <cerrno>
#include <limits>

namespace {
struct PositionReader {
    QByteArray requested;
    quint64 time = 0;
    int result = 0;

    int seek(const QByteArray &cursor) { requested=cursor; return result; }
    int since(quint64 monoUs) { time=monoUs; return result; }
};
}

int main(int argc, char **argv) {
    QCoreApplication app(argc,argv);
    using namespace ktc::journal_detail;

    assert(waitMilliseconds(std::numeric_limits<quint64>::max(),42)==-1);
    assert(waitMilliseconds(499,500)==0);
    assert(waitMilliseconds(500,500)==0);
    assert(waitMilliseconds(501,500)==1);
    assert(waitMilliseconds(1500,500)==1);
    assert(waitMilliseconds(1501,500)==2);
    assert(waitMilliseconds(std::numeric_limits<quint64>::max()-1,0)==
           std::numeric_limits<int>::max());

    // Start in the present, reject previous boot / previous session.
    Checkpoint point{"boot-a",1000,{}};
    PositionReader fake;
    assert(point.resume(fake)==0 && fake.time==1000 && !point.matching);
    assert(!point.accept("boot-b",2000,false));
    assert(!point.accept("boot-a",999,false));
    assert(point.accept("boot-a",1001,false));
    point.cursor = "first";
    assert(point.resume(fake)==0 && fake.requested=="first" && point.matching);
    // Rotation, exact checkpoint survives. A different record with equal
    // microsecond timestamp must not be skipped.
    assert(!point.accept("boot-a",1001,true));
    assert(point.gaps==0 && !point.matching);
    assert(point.accept("boot-a",1001,false));
    point.cursor = "second";
    // Vacuum removed the cursor. sd_journal_next() yielded the next event.
    assert(point.resume(fake)==0);
    assert(point.accept("boot-a",1002,false));
    assert(point.gaps==1 && !point.matching);
    assert(!point.accept("boot-a",1001,false));
    fake.result = -EIO;
    assert(point.resume(fake)==-EIO);

    Mailbox box;
    box.state("valid","Liest");
    box.rotated();
    box.lostCursor();
    constexpr int excess=7;
    for (int i=0; i<queueLimit+excess; ++i) box.post({{"seq",i}});
    auto data = box.take();
    assert(data["dropped"]==excess);
    assert(data["events"].toArray().size()==queueLimit);
    assert(data["events"].toArray().first().toObject()["seq"]==excess);
    box.state("unavailable","Test",EACCES);
    const auto next = box.take();
    assert(next["dropped"]==0 && next["events"].toArray().isEmpty());
    assert(next["gaps"]==1 && next["rotations"]==1 && next["errno"]==EACCES);
    assert(next["status"]=="unavailable");

    const auto thermal = classify("CPU temperature above threshold");
    assert(thermal["kind"]=="kernel_thermal" && thermal["raw"]=="CPU temperature above threshold");
    assert(classify("ACPI EC: timed out")["kind"]=="kernel_acpi");
    assert(classify("NVRM: Xid 42")["kind"]=="kernel_gpu");
    assert(classify("foo")["kind"]=="kernel");
    assert(classify(QByteArray(rawLimit,'x'))["truncated"]==false);
    const auto big = classify(QByteArray(rawLimit+1,'x'));
    assert(big["truncated"]==true && big["raw"].toString().size()==rawLimit);
    const QByteArray binary(2,static_cast<char>(0xff));
    const auto corrupt = classify(binary);
    assert(QByteArray::fromBase64(corrupt["raw_b64"].toString().toLatin1())==binary);

    ktc::KernelJournal none(QStringLiteral("invalid"));
    assert(none.drain()["status"]=="unavailable");
}
