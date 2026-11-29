// DevicesTabController: owns the wiring of the "Devices" tab UI.
// Friend of UiManager so it can drive its private members directly.
#pragma once

#include "uimanager.h"
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QVector>

class QCheckBox;
class QLabel;
class QLineEdit;
class QWidget;
class MultiDeviceCommandPanel;
class ToggleSwitch;
struct DeviceDetails;
namespace DeviceConfigSpec { struct Item; }

class DevicesTabController : public QObject
{
    Q_OBJECT
public:
    explicit DevicesTabController(UiManager *owner, QObject *parent = nullptr);

    // Wires DevicesManager signals and Devices-tab buttons. Call once during
    // UiManager::initialize().
    void setup();

    // Wires the Configuration sub-tab (toggles, JSON, presets, deploy). Called
    // from setup().
    void setupConfigTab();

    // Adds the "Run Command" page (one command on every ticked device).
    // Called from setup().
    void setupCommandTab();

    // Wraps the dashboard sections (sysinfo, stats, wifi, firmware, quick
    // actions, configuration) into styled QFrame cards. Called once from
    // setup() after all widgets exist.
    void polishDashboardCards();

    // Devices tab runtime
    void refreshDevicesTab();
    void refreshCheckedDevicesList();
    void onDevicesOrGroupsChanged();
    void selectDeviceRow(QWidget *row, const UiManager::DeviceInfo &info);
    void updateDeviceDetails(const UiManager::DeviceInfo &info);
    void onDeviceDetailsFetched(const DeviceDetails &details);

private:
    // Returns target serials: all checked online devices, or the single
    // currently-selected device as fallback. Empty when nothing is selected.
    QStringList selectedSerials() const;

    // Convenience: dispatch an AdbCommand factory (e.g. AdbCommand::rebootDevice)
    // to every selected serial via DevicesManager. Used to collapse the
    // repeated for-loop boilerplate in quick-action button slots.
    void runOnSelected(QStringList (*adbCommandFactory)(const QString &));

    // Spawns the firmware-flash progress dialog and runs `download.sh` in
    // parallel for each selected serial. Validates inputs (selection, path,
    // script presence) and warns the user via QMessageBox on failure.
    void runFlashFirmware();

    // ── Configuration card ───────────────────────────────────────────────────
    // Every setting row carries an "include" tick. Only ticked settings go
    // into the JSON view, Deploy, Export and presets; changing a setting ticks
    // it. Unticked settings are never written, so a deploy cannot overwrite
    // what the user did not choose.
    struct ConfigRow {
        const DeviceConfigSpec::Item *item = nullptr;
        QCheckBox    *include = nullptr;
        ToggleSwitch *toggle  = nullptr;   ///< on/off settings
        QLineEdit    *edit    = nullptr;   ///< text settings (locale)
    };

    /** The ticked settings, as the JSON that is shown, deployed and saved. */
    QJsonObject buildConfigJson() const;
    /** Show @p config: its settings get its values and are ticked, all others are unticked. */
    void applyConfigJson(const QJsonObject &config);
    void setAllConfigIncluded(bool included);
    /** Refresh the JSON view, the selection summary and the Deploy label. */
    void updateConfigView();
    /** Confirm, then write the ticked settings to every ticked device. */
    void deployConfig();

    // ── Run Command page ─────────────────────────────────────────────────────
    /** Hand the ticked online devices to the Run Command page. */
    void refreshCommandTargets();

    UiManager *m_owner = nullptr;

    QVector<ConfigRow>       m_configRows;
    bool                     m_applyingConfig = false;   ///< values set by code, not the user
    QLabel                  *m_configSelectionLabel = nullptr;
    MultiDeviceCommandPanel *m_commandPanel = nullptr;
};
