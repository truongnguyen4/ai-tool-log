#include "devicestabcontroller.h"
#include "uimanager.h"
#include "mainwindow.h"
#include "ui_mainwindow.h"
#include "devicesmanager.h"
#include "adbexecutor.h"
#include "adbmanager.h"
#include "deviceconfigspec.h"
#include "jsonfileio.h"
#include "presetdialogs.h"
#include "toggleswitch.h"
#include "widgetstyling.h"
#include "components/components.h"

#include <QCheckBox>
#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrent>

namespace {

/** Device names shown in the deploy confirmation before "+N more". */
constexpr int kConfirmNamesShown = 6;

/**
 * Minimum width of a setting's title / description. It was 280 px before
 * the "include" tick took 40 px (box + spacing) of each row: rows keep the
 * minimum width they had, so the settings list still fits its card — wider
 * rows than the scroll area left the toggles drawn over the text.
 */
constexpr int kSettingTextMinWidth = 240;

} // namespace

void DevicesTabController::setupConfigTab()
{
    UiManager *uim = m_owner;
    Ui::MainWindow *ui = uim->m_ui;

    // Default: Developer Options is normally already enabled on engineering
    // devices (since the user is using adb), so reflect that in the UI.
    // These are only the values a setting starts from: nothing is ticked, so
    // nothing is written until the user picks it.
    if (ui->devDevOptsToggle) {
        ui->devDevOptsToggle->setChecked(true);
        ui->devAdbWifiToggle->setChecked(true);
        ui->devBluetoothToggle->setChecked(true);
        ui->devWifiToggle->setChecked(true);
        ui->devTimeFormatToggle->setChecked(true);
        ui->devAllowMockToggle->setChecked(true);
        ui->devStayAwakeToggle->setChecked(true);
    }

    // Shrink description labels (name ends with "Desc") for compactness.
    // Use stylesheet (font-size + color) so it overrides any inherited font.
    if (ui->devConfigTabWidget) {
        const auto allLabels = ui->devConfigTabWidget->findChildren<QLabel *>();
        for (QLabel *lbl : allLabels) {
            const QString name = lbl->objectName();
            if (name.endsWith(QStringLiteral("Desc"))) {
                lbl->setStyleSheet(QStringLiteral(
                    "font-size: 10px; font-weight: normal; color: rgba(255,255,255,150);"));
                lbl->setMinimumWidth(kSettingTextMinWidth);
            } else if (name.endsWith(QStringLiteral("Label"))) {
                lbl->setMinimumWidth(kSettingTextMinWidth);
            }
        }
    }

    // ── Selection summary above the JSON view ────────────────────────────────
    {
        auto *selectionRow = new QHBoxLayout;
        selectionRow->setSpacing(6);
        m_configSelectionLabel = UiComponents::Label::caption(QString());
        m_configSelectionLabel->setObjectName(QStringLiteral("devConfigSelection"));
        auto *selectAll = UiComponents::Button::make(tr("Select all"),
                                                     UiComponents::ButtonVariant::Ghost,
                                                     nullptr, UiComponents::ButtonSize::Small);
        selectAll->setObjectName(QStringLiteral("devConfigSelectAll"));
        selectAll->setToolTip(tr("Tick every setting: Deploy then writes all of them"));
        auto *selectNone = UiComponents::Button::make(tr("Clear"),
                                                      UiComponents::ButtonVariant::Ghost,
                                                      nullptr, UiComponents::ButtonSize::Small);
        selectNone->setObjectName(QStringLiteral("devConfigSelectNone"));
        selectNone->setToolTip(tr("Untick every setting"));
        selectionRow->addWidget(m_configSelectionLabel, 1);
        selectionRow->addWidget(selectAll);
        selectionRow->addWidget(selectNone);
        // Between the button row and the JSON view, which keeps its stretch.
        ui->devJsonPanelVLayout->insertLayout(1, selectionRow);

        connect(selectAll, &QPushButton::clicked, this, [this] { setAllConfigIncluded(true); });
        connect(selectNone, &QPushButton::clicked, this, [this] { setAllConfigIncluded(false); });
    }

    // The view's own placeholder would be drawn in the log font (Settings →
    // Font, often tiny); the hint keeps the interface's caption size.
    ui->devJsonView->setPlaceholderText(QString());
    WidgetStyling::addEmptyStateHint(
        ui->devJsonView,
        tr("No setting ticked.\n\n"
           "Tick the settings to write (changing a setting ticks it). Deploy, Export "
           "and Save preset use only the ticked settings; every other setting stays "
           "as it is on the device."));
    ui->devBtnDeployConfig->setToolTip(
        tr("Write the ticked settings to every ticked device. Unticked settings are not touched."));

    // ── One "include" tick per setting row ───────────────────────────────────
    struct RowWidgets {
        const char   *key;
        QHBoxLayout  *row;
        ToggleSwitch *toggle;
        QLineEdit    *edit;
    };
    const RowWidgets rows[] = {
        {"stay_awake",                   ui->devStayAwakeHLayout,       ui->devStayAwakeToggle,       nullptr},
        {"allow_mock_modem",             ui->devAllowMockHLayout,       ui->devAllowMockToggle,       nullptr},
        {"verifier_verify_adb_installs", ui->devVerifyAdbHLayout,       ui->devVerifyAdbToggle,       nullptr},
        {"system_locale",                ui->devLocaleHLayout,          nullptr,                      ui->devLocaleEdit},
        {"time_12_24",                   ui->devTimeFormatHLayout,      ui->devTimeFormatToggle,      nullptr},
        {"wifi",                         ui->devWifiHLayout,            ui->devWifiToggle,            nullptr},
        {"bluetooth",                    ui->devBluetoothHLayout,       ui->devBluetoothToggle,       nullptr},
        {"airplane_mode",                ui->devAirplaneHLayout,        ui->devAirplaneToggle,        nullptr},
        {"auto_time",                    ui->devAutoTimeHLayout,        ui->devAutoTimeToggle,        nullptr},
        {"nfc",                          ui->devNfcHLayout,             ui->devNfcToggle,             nullptr},
        {"battery_saver",                ui->devBatterySaverHLayout,    ui->devBatterySaverToggle,    nullptr},
        {"developer_options",            ui->devDevOptsHLayout,         ui->devDevOptsToggle,         nullptr},
        {"adb_wifi",                     ui->devAdbWifiHLayout,         ui->devAdbWifiToggle,         nullptr},
        {"hidden_api_allow",             ui->devHiddenApiHLayout,       ui->devHiddenApiToggle,       nullptr},
        {"auto_rotate",                  ui->devAutoRotateHLayout,      ui->devAutoRotateToggle,      nullptr},
        {"show_touches",                 ui->devShowTouchesHLayout,     ui->devShowTouchesToggle,     nullptr},
        {"pointer_location",             ui->devPointerLocationHLayout, ui->devPointerLocationToggle, nullptr},
        {"dark_mode",                    ui->devDarkModeHLayout,        ui->devDarkModeToggle,        nullptr},
        {"force_rtl",                    ui->devForceRtlHLayout,        ui->devForceRtlToggle,        nullptr},
        {"animations_enabled",           ui->devAnimationsHLayout,      ui->devAnimationsToggle,      nullptr},
    };

    for (const RowWidgets &widgets : rows) {
        const DeviceConfigSpec::Item *item = nullptr;
        for (const DeviceConfigSpec::Item &candidate : DeviceConfigSpec::items()) {
            if (candidate.key == QLatin1String(widgets.key)) {
                item = &candidate;
                break;
            }
        }
        Q_ASSERT(item);
        if (!item || !widgets.row || (!widgets.toggle && !widgets.edit))
            continue;

        auto *include = new QCheckBox;
        include->setObjectName(QStringLiteral("devInclude_") + item->key);
        include->setToolTip(tr("Include \"%1\" in Deploy, Export and Save preset.\n"
                               "When unticked, this setting is left as it is on the device.")
                                .arg(item->label));
        widgets.row->insertWidget(0, include);
        m_configRows.append({item, include, widgets.toggle, widgets.edit});

        connect(include, &QCheckBox::toggled, this, [this] {
            if (!m_applyingConfig)
                updateConfigView();
        });

        // A setting the user changes is a setting they want written.
        if (widgets.toggle) {
            connect(widgets.toggle, &ToggleSwitch::toggled, this, [this, include] {
                if (m_applyingConfig)
                    return;
                include->setChecked(true);
                updateConfigView();
            });
        }
        if (widgets.edit) {
            // textEdited: typing only, not setText() from a preset.
            connect(widgets.edit, &QLineEdit::textEdited, this, [this, include](const QString &text) {
                if (!m_applyingConfig && !text.trimmed().isEmpty())
                    include->setChecked(true);
            });
            connect(widgets.edit, &QLineEdit::textChanged, this, [this] {
                if (!m_applyingConfig)
                    updateConfigView();
            });
        }
    }

    updateConfigView();

    // ── Export JSON button ──────────────────────────────────────────────────
    connect(ui->devBtnExportJson, &QPushButton::clicked, this, [this, uim]() {
        const QJsonObject config = buildConfigJson();
        if (DeviceConfigSpec::count(config) == 0) {
            QMessageBox::information(uim->m_mainWindow, tr("Export Device Configuration"),
                                     tr("No setting is ticked. Tick the settings to export first."));
            return;
        }
        const QString filePath = QFileDialog::getSaveFileName(
            uim->m_mainWindow, tr("Export Device Configuration"),
            QDir::homePath() + "/device_config.json",
            tr("JSON Files (*.json)"));
        if (filePath.isEmpty()) return;

        QString errorMsg;
        if (!JsonFileIo::writeFile(filePath, QJsonDocument(config), errorMsg)) {
            QMessageBox::warning(uim->m_mainWindow, tr("Export Failed"),
                                 tr("Could not write to file:\n%1").arg(errorMsg));
            return;
        }
        QMessageBox::information(uim->m_mainWindow, tr("Export Successful"),
                                 tr("Configuration exported to:\n%1").arg(filePath));
    });

    // ── Import JSON button ──────────────────────────────────────────────────
    connect(ui->devBtnImportJson, &QPushButton::clicked, this, [this, uim]() {
        const QString filePath = QFileDialog::getOpenFileName(
            uim->m_mainWindow, tr("Import Device Configuration"),
            QDir::homePath(),
            tr("JSON Files (*.json)"));
        if (filePath.isEmpty()) return;

        QJsonDocument doc;
        QString errorMsg;
        if (!JsonFileIo::readFile(filePath, doc, errorMsg)) {
            QMessageBox::warning(uim->m_mainWindow, tr("Import Failed"),
                                 tr("Could not open file:\n%1").arg(errorMsg));
            return;
        }

        const int settings = DeviceConfigSpec::count(doc.object());
        if (settings == 0) {
            QMessageBox::warning(uim->m_mainWindow, tr("Import Failed"),
                                 tr("The file holds no known device setting:\n%1").arg(filePath));
            return;
        }
        applyConfigJson(doc.object());

        QMessageBox::information(uim->m_mainWindow, tr("Import Successful"),
                                 tr("Loaded %n setting(s) from:\n%1\n\n"
                                    "Only these settings are ticked now.", nullptr, settings)
                                     .arg(filePath));
    });

    // ── Deploy to Device button ─────────────────────────────────────────────
    connect(ui->devBtnDeployConfig, &QPushButton::clicked, this, [this] { deployConfig(); });

    // ── Preset management ───────────────────────────────────────────────────

    // Save preset — the ticked settings only, under a name the user types.
    connect(ui->devBtnSavePreset, &QPushButton::clicked, this, [this, uim]() {
        const QJsonObject config = buildConfigJson();
        const int settings = DeviceConfigSpec::count(config);
        if (settings == 0) {
            QMessageBox::information(uim->m_mainWindow, tr("Save Preset"),
                                     tr("No setting is ticked. Tick the settings to keep "
                                        "in the preset first."));
            return;
        }
        const QString name = PresetDialogs::askPresetName(
            uim->m_mainWindow,
            tr("Save Configuration Preset"),
            tr("Enter a name for this preset:"));
        if (name.isEmpty()) return;

        QJsonDocument doc(config);
        DevicesManager::instance().saveConfigPreset(name, doc.toJson(QJsonDocument::Compact));
        QMessageBox::information(uim->m_mainWindow, tr("Save Preset"),
                                 tr("Preset \"%1\" saved with %n setting(s).", nullptr, settings)
                                     .arg(name));
    });

    // Load preset — shared dialog with delete support. The preset's settings
    // are ticked, every other one is unticked.
    connect(ui->devBtnLoadPreset, &QPushButton::clicked, this, [this, uim]() {
        const QString name = PresetDialogs::pickPresetWithDelete(
            uim->m_mainWindow,
            tr("Load Configuration Preset"),
            tr("Select a preset to load:"),
            DevicesManager::instance().configPresetStore());
        if (name.isEmpty()) return;

        const QByteArray data = DevicesManager::instance().loadConfigPreset(name);
        if (data.isEmpty()) return;

        QJsonDocument doc = QJsonDocument::fromJson(data);
        if (doc.isNull()) return;

        if (DeviceConfigSpec::count(doc.object()) == 0) {
            QMessageBox::warning(uim->m_mainWindow, tr("Load Configuration Preset"),
                                 tr("Preset \"%1\" holds no known device setting.").arg(name));
            return;
        }
        applyConfigJson(doc.object());
    });
}

QJsonObject DevicesTabController::buildConfigJson() const
{
    QJsonObject root;
    for (const ConfigRow &row : m_configRows) {
        if (!row.include->isChecked())
            continue;
        const QJsonValue value = row.toggle ? QJsonValue(row.toggle->isChecked())
                                            : QJsonValue(row.edit->text().trimmed());
        QJsonObject section = root.value(row.item->section).toObject();
        section.insert(row.item->key, value);
        root.insert(row.item->section, section);
    }
    return DeviceConfigSpec::normalized(root);
}

void DevicesTabController::applyConfigJson(const QJsonObject &config)
{
    m_applyingConfig = true;
    for (const ConfigRow &row : std::as_const(m_configRows)) {
        const QJsonValue value = DeviceConfigSpec::valueOf(config, *row.item);
        bool present = !value.isUndefined();
        if (present && row.edit && value.toString().trimmed().isEmpty())
            present = false;   // an empty locale is not a setting to write
        if (present) {
            if (row.toggle)
                row.toggle->setChecked(value.toBool());
            else
                row.edit->setText(value.toString().trimmed());
        }
        row.include->setChecked(present);
    }
    m_applyingConfig = false;
    updateConfigView();
}

void DevicesTabController::setAllConfigIncluded(bool included)
{
    m_applyingConfig = true;
    for (const ConfigRow &row : std::as_const(m_configRows))
        row.include->setChecked(included);
    m_applyingConfig = false;
    updateConfigView();
}

void DevicesTabController::updateConfigView()
{
    Ui::MainWindow *ui = m_owner->m_ui;
    const QJsonObject config = buildConfigJson();
    const int settings = DeviceConfigSpec::count(config);

    ui->devJsonView->setPlainText(
        settings > 0 ? QString::fromUtf8(QJsonDocument(config).toJson(QJsonDocument::Indented))
                     : QString());
    ui->devBtnDeployConfig->setText(settings > 0 ? tr("Deploy (%1)").arg(settings) : tr("Deploy"));

    if (m_configSelectionLabel) {
        m_configSelectionLabel->setText(
            settings > 0 ? tr("%1 of %2 settings ticked: only these are written")
                               .arg(settings).arg(DeviceConfigSpec::items().size())
                         : tr("No setting ticked: nothing will be written"));
    }
}

void DevicesTabController::deployConfig()
{
    UiManager *uim = m_owner;

    const QStringList serials = selectedSerials();
    if (serials.isEmpty()) {
        QMessageBox::warning(uim->m_mainWindow, tr("No Device"),
                             tr("Please select a device or group first."));
        return;
    }

    const QJsonObject config = buildConfigJson();
    const QStringList settings = DeviceConfigSpec::describe(config);
    if (settings.isEmpty()) {
        QMessageBox::information(
            uim->m_mainWindow, tr("Deploy Configuration"),
            tr("No setting is ticked, so there is nothing to write.\n\n"
               "Tick the settings to deploy (changing a setting ticks it). "
               "Only ticked settings are written; the others stay as they are on the device."));
        return;
    }

    // Say exactly what is about to change, and where, before writing it.
    QStringList names;
    const QList<AdbDevice> connected = DevicesManager::instance().connectedDevices();
    for (const QString &serial : serials) {
        QString name = serial;
        for (const AdbDevice &device : connected) {
            if (device.id == serial) {
                name = device.name;
                break;
            }
        }
        names << name;
    }
    if (names.size() > kConfirmNamesShown) {
        const int more = int(names.size()) - kConfirmNamesShown;
        names = names.mid(0, kConfirmNamesShown);
        names << tr("+%1 more").arg(more);
    }

    QMessageBox confirm(QMessageBox::Question, tr("Deploy Configuration"),
                        tr("Write %n setting(s) to %1 device(s)?", nullptr, int(settings.size()))
                            .arg(serials.size()),
                        QMessageBox::Yes | QMessageBox::Cancel, uim->m_mainWindow);
    confirm.setObjectName(QStringLiteral("devDeployConfirm"));
    confirm.setInformativeText(
        QStringLiteral("• ") + settings.join(QStringLiteral("\n• "))
        + QStringLiteral("\n\n") + tr("Devices: %1").arg(names.join(QStringLiteral(", ")))
        + QStringLiteral("\n\n") + tr("Settings that are not ticked are not touched."));
    confirm.setDefaultButton(QMessageBox::Yes);
    if (confirm.exec() != QMessageBox::Yes)
        return;

    QVector<QPair<QString, QStringList>> commands;
    for (const QString &serial : serials)
        for (const QStringList &args : DeviceConfigSpec::commandsFor(serial, config))
            commands.append({serial, args});

    uim->m_ui->devBtnDeployConfig->setEnabled(false);
    const QString adbPath = AdbManager::instance().getAdbPath();
    const QPointer<UiManager> owner(uim);
    (void)QtConcurrent::run([owner, adbPath, commands, deviceCount = serials.size()]() {
        QStringList failures;
        for (const auto &command : commands) {
            const AdbProcessResult result = AdbExecutor::run(adbPath, command.second, 10000);
            if (!result.succeeded()) {
                failures << QStringLiteral("%1: %2")
                                .arg(command.first, result.errorMessage());
            }
        }

        if (!owner)
            return;
        QMetaObject::invokeMethod(owner, [owner, failures, deviceCount]() {
            if (!owner)
                return;
            UiManager *uim = owner.data();
            uim->m_ui->devBtnDeployConfig->setEnabled(true);
            if (failures.isEmpty()) {
                QMessageBox::information(
                    uim->m_mainWindow, tr("Deploy Successful"),
                    tr("Configuration deployed to %1 device(s).").arg(deviceCount));
                return;
            }

            QMessageBox::warning(
                uim->m_mainWindow, tr("Deploy Completed With Errors"),
                tr("Some commands failed:\n%1").arg(failures.join(QLatin1Char('\n'))));
        }, Qt::QueuedConnection);
    });
}
