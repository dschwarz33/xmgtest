#ifndef KTC_OASIS_SIMULATOR
#error OASIS simulator client requires the isolated D-Bus transport
#endif
#include "oasis.hpp"

#include <QCoreApplication>
#include <QJsonDocument>
#include <cstdio>

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (!qEnvironmentVariable("KTC_TEST_ADDRESS").startsWith("unix:path=/"))
        return 2;
    const auto response = ktc::oasis(app.arguments().mid(1));
    std::puts(QJsonDocument(response).toJson(QJsonDocument::Compact).constData());
    return response["ok"].toBool() ? 0 : 1;
}
