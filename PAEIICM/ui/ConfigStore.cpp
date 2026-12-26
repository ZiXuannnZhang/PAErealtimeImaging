#include "ConfigStore.h"
#include "Paf8Protocol.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <cmath>
#include <stdexcept>

namespace ConfigStore
{
namespace
{
constexpr const char *keys[] = {"motor1", "", "", "laser1Clk", "laser1Q", "laser2Clk", "laser2Q", "daqSync"};

[[noreturn]] void fail(const QString &message)
{
    throw std::runtime_error(message.toUtf8().constData());
}

bool flag(const QJsonObject &obj, const QString &key)
{
    if (!obj.value(key).isBool())
        fail("配置开关无效：" + key);
    return obj.value(key).toBool();
}

double number(const QJsonObject &obj, const QString &key)
{
    const auto v = obj.value(key);
    if (!v.isDouble() || !std::isfinite(v.toDouble()))
        fail("配置数值无效：" + key);
    return v.toDouble();
}

uint32_t integer(const QJsonObject &obj, const QString &key)
{
    const double v = number(obj, key);
    if (v < 0 || v > UINT32_MAX || std::trunc(v) != v)
        fail("配置需要无符号整数：" + key);
    return static_cast<uint32_t>(v);
}
} // namespace

paf8::ControlConfig load(const QString &path, Migration *migration)
{
    if (migration)
        *migration = {};
    QFile file(path);
    if (!file.exists())
        return paf8::ControlConfig::makeDefault();
    if (!file.open(QIODevice::ReadOnly))
        fail("无法读取配置：" + file.errorString());
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(file.readAll(), &error);
    if (file.error() != QFileDevice::NoError)
        fail("配置读取失败：" + file.errorString());
    if (error.error != QJsonParseError::NoError)
        fail("配置格式错误：" + error.errorString());
    const auto root = doc.object();
    const int version = root.value("schemaVersion").toInt();
    if (version != 1 && version != 2)
        fail("不支持的配置版本");
    paf8::ControlConfig c;
    const auto port = root.value("port").toString().trimmed();
    if (port.isEmpty())
        fail("配置串口不能为空");
    c.port = port.toStdString();
    std::array<bool, 8> enabled{};
    if (version == 1)
    {
        const QString backup = QFileInfo(path).absoluteDir().filePath("config.v1.bak.json");
        if (!QFileInfo(backup).isFile() && !QFile::copy(path, backup))
        {
            if (migration)
                migration->backupFailed = true;
            fail("无法备份旧配置，已阻止保存与启动");
        }
        if (migration)
            migration->requiresConfirm = true;
    }
    const auto motor = root.value("motor").toObject();
    c.motor = {integer(motor, "stepsPerCycle"), integer(motor, "totalSteps"), flag(motor, "clockwise")};
    const auto channels = root.value("channels").toObject();
    for (int g : paf8::visible)
    {
        const auto channel = channels.value(keys[g]).toObject();
        if (version == 1)
            enabled[g] = flag(channel, "enabled");
        c.channels[g] = {flag(channel, "activeLow"), number(channel, "frequencyHz"),
                         number(channel, "widthUs"), number(channel, "delayUs")};
    }
    if (version == 2)
    {
        if (root.contains("buzzerAlertOnly"))
            c.buzzerAlertOnly = flag(root, "buzzerAlertOnly");
        auto sw = root.value("switches").toObject();
        c.switches = {flag(sw, "motor"), flag(sw, "laser"), flag(sw, "laser1"), flag(sw, "laser2"), flag(sw, "daq")};
        auto w = root.value("warmup").toObject();
        c.warmup = {flag(w, "enabled"), number(w, "seconds")};
        try
        {
            paf8::Paf8Protocol::compile(c, 1);
        }
        catch (const std::runtime_error &e)
        {
            if (!migration)
                throw;
            migration->requiresConfirm = true;
            migration->preserveJsonPolarity = true;
            migration->warning = QString("已保留原配置。%1。请修正后点击“离线检查”，此前禁止启动和覆盖保存。")
                                     .arg(QString::fromUtf8(e.what()));
        }
        return c;
    }

    QStringList notes;
    auto paired = [&](int clock) {
        if (enabled[clock] != enabled[clock + 1])
            notes << QString("旧配置中激光 %1（Ch%2/Ch%3）仅启用了%4，已安全关闭该组。")
                         .arg((clock - 1) / 2).arg(clock).arg(clock + 1).arg(enabled[clock] ? "外触发" : "Q");
        return enabled[clock] && enabled[clock + 1];
    };
    bool first = paired(3), second = paired(5);
    c.switches = {enabled[0], first || second, first, second, enabled[7]};
    if (flag(root, "lockToQ"))
    {
        double hz = 0;
        for (int q : {4, 6})
            if (enabled[q])
                hz = std::max(hz, c.channels[q].frequencyHz);
        for (int g : {0, 7})
        {
            auto &manual = c.channels[g].frequencyHz;
            if (hz > 0 && hz != manual)
            {
                notes << QString("旧版锁频已移除，%1 原手填 %2 Hz，按旧实际运行频率 %3 Hz 载入。")
                             .arg(paf8::names[g]).arg(manual, 0, 'g', 17).arg(hz, 0, 'g', 17);
                manual = hz;
            }
        }
    }
    notes << "请确认各组开关和频率，点击“离线检查”保存新版配置后再运行。";
    if (migration)
        migration->warning = notes.join("\n");
    return c;
}

void save(const QString &path, const paf8::ControlConfig &c)
{
    const auto port = QString::fromStdString(c.port).trimmed();
    if (port.isEmpty())
        fail("配置串口不能为空");
    const QJsonObject motor{{"stepsPerCycle", qint64(c.motor.stepsPerCycle)},
                            {"totalSteps", qint64(c.motor.totalSteps)},
                            {"clockwise", c.motor.clockwise}};
    QJsonObject channels;
    for (int g : paf8::visible)
    {
        const auto &ch = c.channels[g];
        channels.insert(keys[g], QJsonObject{{"activeLow", ch.activeLow},
                                             {"frequencyHz", ch.frequencyHz},
                                             {"widthUs", ch.widthUs},
                                             {"delayUs", ch.delayUs}});
    }
    const auto &s = c.switches;
    const QJsonObject switches{{"motor", s.motor}, {"laser", s.laser}, {"laser1", s.laser1},
                               {"laser2", s.laser2}, {"daq", s.daq}};
    const QJsonObject warmup{{"enabled", c.warmup.enabled}, {"seconds", c.warmup.seconds}};
    const QJsonObject root{{"schemaVersion", 2}, {"port", port}, {"switches", switches}, {"warmup", warmup},
                           {"motor", motor}, {"channels", channels}, {"buzzerAlertOnly", c.buzzerAlertOnly}};
    const auto bytes = QJsonDocument(root).toJson();
    const auto dir = QFileInfo(path).absoluteDir();
    if (!dir.mkpath("."))
        fail("无法创建配置目录：" + dir.absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        fail("配置保存失败：" + file.errorString());
}
} // namespace ConfigStore
