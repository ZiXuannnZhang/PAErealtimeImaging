#include "AppInfo.h"
#include "MainWindow.h"
#include "UiSelfTest.h"
#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QTemporaryDir>
#include <cstdio>

namespace
{
QString defaultConfigPath()
{
    const QDir appData(qEnvironmentVariable("LOCALAPPDATA"));
    const QString target = appData.filePath("PAEIICM/config.json");
    if (!QFile::exists(target))
    {
        // One-time read-only seed from pre-rename standalone location if present.
        const QString legacy = appData.filePath("PAimage_FPGA_Minimal/config.json");
        if (QFile::exists(legacy))
        {
            QDir().mkpath(QFileInfo(target).absolutePath());
            QFile::copy(legacy, target);
        }
    }
    return target;
}
} // namespace

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
    {
        if (QByteArray(argv[i]) == "--version")
        {
            const QByteArray line = formatVersionSummary().toUtf8();
            std::fwrite(line.constData(), 1, static_cast<size_t>(line.size()), stdout);
            std::fputc('\n', stdout);
            std::fflush(stdout);
            return 0;
        }
    }
    bool offline = false;
    for (int i = 1; i < argc; i++)
        if (QByteArray(argv[i]) == "--test-ui" || QByteArray(argv[i]) == "--screenshot")
            offline = true;
    if (offline)
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    app.setApplicationName("PAEIICM");
    app.setApplicationVersion(QStringLiteral(PAEIICM_VERSION_STRING));
    if (offline)
    {
        const auto fonts = qEnvironmentVariable("WINDIR") + "/Fonts/";
        for (auto font : {"msyh.ttc", "msyhbd.ttc", "consola.ttf"})
            QFontDatabase::addApplicationFont(fonts + font);
        if (!QFontMetrics(QFont("Microsoft YaHei UI")).inFont(QChar(u'电')))
            return 3;
    }
    app.setWindowIcon(QIcon(":/icons/app.ico"));
    app.setStyle("Fusion");
    QFile css(":/styles.qss");
    if (!css.open(QIODevice::ReadOnly))
        return 2;
    app.setStyleSheet(QString::fromUtf8(css.readAll()));
    QCommandLineParser parser;
    parser.addOption({"config", "Configuration JSON", "path"});
    parser.addOption({"log", "Self-test log", "path"});
    parser.addOption({"test-ui", "Offline self-test"});
    parser.addOption({"screenshot", "Offline PNGs", "prefix"});
    parser.addOption({"version", "Print version and build identity"});
    if (!parser.parse(app.arguments()))
        return 2;
    QString path = parser.value("config");
    if (offline)
    {
        QTemporaryDir temp;
        if (!temp.isValid())
            return 2;
        app.setQuitOnLastWindowClosed(false);
        return uiTest(path.isEmpty() ? temp.filePath("config.json") : path, parser.value("log"),
                      parser.value("screenshot"));
    }
    if (path.isEmpty())
        path = defaultConfigPath();
    MainWindow w(path, std::make_shared<paf8::Win32SerialTransport>());
    w.show();
    return app.exec();
}
