#include "deviceconfigspec.h"

#include "adbcommand.h"

#include <QCoreApplication>

namespace DeviceConfigSpec {

const QString kDeviceSettings = QStringLiteral("device_settings");
const QString kDisplay        = QStringLiteral("display");

namespace {

const QString kLegacyMockKey = QStringLiteral("allow_mock_locations");
const QString kMockKey       = QStringLiteral("allow_mock_modem");

QString tr(const char *text)
{
    return QCoreApplication::translate("DeviceConfigSpec", text);
}

// Bool settings: the existing AdbCommand factory, fed the JSON value as bool.
template <QStringList (*Factory)(const QString &, bool)>
QStringList boolCommand(const QString &serial, const QJsonValue &value)
{
    return Factory(serial, value.toBool());
}

QStringList localeCommand(const QString &serial, const QJsonValue &value)
{
    return AdbCommand::setSystemLocale(serial, value.toString());
}

QVector<Item> buildItems()
{
    using V = ValueType;
    const QString ds = kDeviceSettings;
    const QString dp = kDisplay;
    // Order = the order Deploy has always written them in.
    return {
        {ds, QStringLiteral("stay_awake"),                   tr("Stay Awake"),          V::Bool, &boolCommand<&AdbCommand::stayAwake>},
        {ds, kMockKey,                                       tr("Allow Mock Modem"),    V::Bool, &boolCommand<&AdbCommand::setMockModem>},
        {ds, QStringLiteral("verifier_verify_adb_installs"), tr("Verify ADB Installs"), V::Bool, &boolCommand<&AdbCommand::setVerifyAdbInstalls>},
        {ds, QStringLiteral("system_locale"),                tr("System Locale"),       V::Text, &localeCommand},
        {ds, QStringLiteral("time_12_24"),                   tr("24-Hour Time"),        V::Bool, &boolCommand<&AdbCommand::setTimeFormat>},
        {ds, QStringLiteral("wifi"),                         tr("Wi-Fi"),               V::Bool, &boolCommand<&AdbCommand::setWifiEnabled>},
        {ds, QStringLiteral("bluetooth"),                    tr("Bluetooth"),           V::Bool, &boolCommand<&AdbCommand::setBluetoothEnabled>},
        {ds, QStringLiteral("airplane_mode"),                tr("Airplane Mode"),       V::Bool, &boolCommand<&AdbCommand::setAirplaneMode>},
        {ds, QStringLiteral("auto_time"),                    tr("Automatic Time (NTP)"),V::Bool, &boolCommand<&AdbCommand::setAutoTime>},
        {ds, QStringLiteral("nfc"),                          tr("NFC"),                 V::Bool, &boolCommand<&AdbCommand::setNfcEnabled>},
        {ds, QStringLiteral("battery_saver"),                tr("Battery Saver"),       V::Bool, &boolCommand<&AdbCommand::setBatterySaver>},
        {ds, QStringLiteral("developer_options"),            tr("Developer Options"),   V::Bool, &boolCommand<&AdbCommand::setDeveloperOptions>},
        {ds, QStringLiteral("adb_wifi"),                     tr("ADB over Wi-Fi"),      V::Bool, &boolCommand<&AdbCommand::setAdbWifi>},
        {ds, QStringLiteral("hidden_api_allow"),             tr("Allow Hidden APIs"),   V::Bool, &boolCommand<&AdbCommand::setHiddenApiAllow>},
        {dp, QStringLiteral("auto_rotate"),                  tr("Auto-Rotate Screen"),  V::Bool, &boolCommand<&AdbCommand::setAutoRotate>},
        {dp, QStringLiteral("show_touches"),                 tr("Show Touches"),        V::Bool, &boolCommand<&AdbCommand::setShowTouches>},
        {dp, QStringLiteral("pointer_location"),             tr("Pointer Location"),    V::Bool, &boolCommand<&AdbCommand::setPointerLocation>},
        {dp, QStringLiteral("dark_mode"),                    tr("Dark Mode"),           V::Bool, &boolCommand<&AdbCommand::setDarkMode>},
        {dp, QStringLiteral("force_rtl"),                    tr("Force RTL Layout"),    V::Bool, &boolCommand<&AdbCommand::setForceRtl>},
        {dp, QStringLiteral("animations_enabled"),           tr("Animations Enabled"),  V::Bool, &boolCommand<&AdbCommand::setAnimationsEnabled>},
    };
}

QString valueText(const Item &item, const QJsonValue &value)
{
    if (item.type == ValueType::Text)
        return value.toString();
    const bool on = value.toBool();
    if (item.key == QLatin1String("time_12_24"))
        return on ? tr("24-hour") : tr("12-hour");
    return on ? tr("On") : tr("Off");
}

} // namespace

const QVector<Item> &items()
{
    static const QVector<Item> kItems = buildItems();
    return kItems;
}

const Item *find(const QString &section, const QString &key)
{
    for (const Item &item : items())
        if (item.section == section && item.key == key)
            return &item;
    return nullptr;
}

QJsonValue valueOf(const QJsonObject &config, const Item &item)
{
    const QJsonObject section = config.value(item.section).toObject();
    if (section.contains(item.key))
        return section.value(item.key);
    // Presets from older versions named the mock-modem switch this way.
    if (item.key == kMockKey && section.contains(kLegacyMockKey))
        return section.value(kLegacyMockKey);
    return QJsonValue(QJsonValue::Undefined);
}

QJsonObject normalized(const QJsonObject &config)
{
    QJsonObject result;
    for (const Item &item : items()) {
        const QJsonValue value = valueOf(config, item);
        if (value.isUndefined())
            continue;
        if (item.type == ValueType::Text && value.toString().trimmed().isEmpty())
            continue;   // an empty locale was never written
        QJsonObject section = result.value(item.section).toObject();
        section.insert(item.key, item.type == ValueType::Text
                                     ? QJsonValue(value.toString().trimmed())
                                     : QJsonValue(value.toBool()));
        result.insert(item.section, section);
    }
    return result;
}

int count(const QJsonObject &config)
{
    const QJsonObject clean = normalized(config);
    int total = 0;
    for (auto it = clean.begin(); it != clean.end(); ++it)
        total += it.value().toObject().size();
    return total;
}

QVector<QStringList> commandsFor(const QString &serial, const QJsonObject &config)
{
    const QJsonObject clean = normalized(config);
    QVector<QStringList> commands;
    for (const Item &item : items()) {
        const QJsonValue value = valueOf(clean, item);
        if (!value.isUndefined())
            commands.append(item.command(serial, value));
    }
    return commands;
}

QStringList describe(const QJsonObject &config)
{
    const QJsonObject clean = normalized(config);
    QStringList lines;
    for (const Item &item : items()) {
        const QJsonValue value = valueOf(clean, item);
        if (!value.isUndefined())
            lines << QStringLiteral("%1: %2").arg(item.label, valueText(item, value));
    }
    return lines;
}

} // namespace DeviceConfigSpec
