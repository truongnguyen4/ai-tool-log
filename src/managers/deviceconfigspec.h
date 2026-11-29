#ifndef DEVICECONFIGSPEC_H
#define DEVICECONFIGSPEC_H

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>

/**
 * The settings of the Devices tab's CONFIGURATION card: their JSON keys (the
 * format of exported files and saved presets), what each looks like to the
 * user and the adb command that writes it.
 *
 * A configuration holds only the settings to write. Deploy writes exactly
 * those and leaves every other setting on the device as it is.
 *
 * JSON format (unchanged):
 *   { "device_settings": { "stay_awake": true, "system_locale": "en-US", … },
 *     "display":         { "dark_mode": false, … } }
 */
namespace DeviceConfigSpec {

enum class ValueType { Bool, Text };

struct Item {
    QString   section;   ///< "device_settings" or "display"
    QString   key;       ///< JSON key inside the section
    QString   label;     ///< name shown to the user
    ValueType type = ValueType::Bool;
    /** adb arguments that write @p value on the device @p serial. */
    QStringList (*command)(const QString &serial, const QJsonValue &value) = nullptr;
};

extern const QString kDeviceSettings;   ///< "device_settings"
extern const QString kDisplay;          ///< "display"

/** Every known setting, in the order Deploy writes them. */
const QVector<Item> &items();

/** The setting @p key of @p section, or nullptr. */
const Item *find(const QString &section, const QString &key);

/** The value of @p item in @p config, or an undefined value when absent. */
QJsonValue valueOf(const QJsonObject &config, const Item &item);

/**
 * The settings of @p config that can be written: unknown keys and empty
 * texts dropped, the legacy "allow_mock_locations" read as
 * "allow_mock_modem", empty sections left out.
 */
QJsonObject normalized(const QJsonObject &config);

/** Number of settings normalized(@p config) holds. */
int count(const QJsonObject &config);

/** The adb argument lists that write @p config to @p serial, in items() order. */
QVector<QStringList> commandsFor(const QString &serial, const QJsonObject &config);

/** "Stay Awake: On"-style lines, one per setting in @p config. */
QStringList describe(const QJsonObject &config);

} // namespace DeviceConfigSpec

#endif // DEVICECONFIGSPEC_H
