// SPDX-License-Identifier: GPL-3.0-only
/*
 *  TeslaLauncher - Minecraft Launcher with Cloud Synchronization
 *  Copyright (C) 2026 TeslaLauncher Contributors
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, version 3.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "TeslaCloudPage.h"
#include <QAction>
#include <QColor>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSizePolicy>
#include <QSpacerItem>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>
#include "../../../tesla/TeslaAccount.h"
#include "../../../tesla/TeslaAuthManager.h"
#include "../../../tesla/TeslaDevice.h"
#include "../../../tesla/TeslaSyncEngine.h"
#include "Application.h"
#include "InstanceList.h"
#include "minecraft/MinecraftInstance.h"
#include "minecraft/PackProfile.h"
#include "minecraft/auth/AccountList.h"
#include "minecraft/auth/MinecraftAccount.h"
#include "ui/dialogs/TeslaConflictDialog.h"
#include "ui/dialogs/TeslaSnapshotsDialog.h"

TeslaCloudPage::TeslaCloudPage(QWidget* parent) : QWidget(parent), BasePage()
{
    setupUI();

    // Get auth and sync managers from APPLICATION
    auto authManager = APPLICATION->authManager();

    // Connect auth signals
    connect(authManager, &TeslaAuthManager::stateChanged, this, &TeslaCloudPage::onAuthStateChanged);
    connect(authManager, &TeslaAuthManager::loginSucceeded, this, &TeslaCloudPage::onLoginSucceeded);
    connect(authManager, &TeslaAuthManager::logoutCompleted, this, &TeslaCloudPage::onLogoutCompleted);
    connect(authManager, &TeslaAuthManager::devicesChanged, this, &TeslaCloudPage::onDevicesChanged);

    // Connect sync signals
    auto syncEnginePtr = APPLICATION->syncEngine();
    connect(syncEnginePtr, &TeslaSyncEngine::syncProgress, this, &TeslaCloudPage::onSyncProgress);
    connect(syncEnginePtr, &TeslaSyncEngine::syncCompleted, this, &TeslaCloudPage::onSyncCompleted);
    connect(syncEnginePtr, &TeslaSyncEngine::conflictDetected, this, &TeslaCloudPage::onConflictDetected);
    connect(syncEnginePtr, &TeslaSyncEngine::validationCompleted, this, &TeslaCloudPage::onValidationCompleted);
    connect(syncEnginePtr, &TeslaSyncEngine::instanceSyncStatesRefreshed, this, &TeslaCloudPage::onInstanceSyncStatesRefreshed);

    // Initial UI update
    updateAuthUI();

    // Pull the authoritative cloud state once the page exists so already-synced
    // instances show up in the Synchronized tab immediately.
    if (authManager->isMicrosoftAccount()) {
        QTimer::singleShot(0, syncEnginePtr, &TeslaSyncEngine::refreshInstanceSyncStates);
    }
}

TeslaCloudPage::~TeslaCloudPage() = default;

void TeslaCloudPage::setupUI()
{
    auto mainLayout = new QVBoxLayout(this);
    mainLayout->setSpacing(16);
    mainLayout->setContentsMargins(16, 16, 16, 16);

    // Create scroll area for responsiveness
    auto scrollArea = new QScrollArea();
    scrollArea->setWidgetResizable(true);
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto contentWidget = new QWidget();
    auto contentLayout = new QVBoxLayout(contentWidget);
    contentLayout->setSpacing(16);
    contentLayout->setContentsMargins(0, 0, 0, 0);

    // Tesla Cloud branding
    auto logoLabel = new QLabel();
    logoLabel->setObjectName("teslaCloudLogo");
    QPixmap logoPixmap(":/tesla/logo.jpg");
    if (!logoPixmap.isNull()) {
        logoLabel->setPixmap(logoPixmap.scaled(96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
    logoLabel->setAlignment(Qt::AlignHCenter);
    contentLayout->addWidget(logoLabel);

    // Create sections
    createAuthSection();
    createDeviceSection();
    createInstanceSection();
    createSyncActivitySection();
    createStorageSection();
    createLifecycleSection();

    contentLayout->addWidget(m_authWidget);
    contentLayout->addWidget(m_deviceWidget);
    contentLayout->addWidget(m_instanceWidget);
    contentLayout->addWidget(m_syncWidget);
    contentLayout->addWidget(m_storageWidget);
    contentLayout->addWidget(m_lifecycleWidget);
    contentLayout->addStretch();

    scrollArea->setWidget(contentWidget);
    mainLayout->addWidget(scrollArea);
}

void TeslaCloudPage::createAuthSection()
{
    m_authWidget = new QGroupBox(tr("Tesla Cloud (Microsoft account)"));
    m_authWidget->setObjectName("teslaAuthGroup");
    auto layout = new QVBoxLayout(m_authWidget);

    // Status row
    auto statusLayout = new QHBoxLayout();
    m_authStatusLabel = new QLabel(tr("Not signed in"));
    m_authStatusLabel->setObjectName("authStatusLabel");
    statusLayout->addWidget(m_authStatusLabel);
    statusLayout->addStretch();

    // Cloud sync deliberately has no separate email/password sign-in: it uses
    // the Microsoft account that is already signed in to Minecraft.
    m_loginButton = new QPushButton(tr("Use my Minecraft account"));
    m_loginButton->setObjectName("primaryButton");
    connect(m_loginButton, &QPushButton::clicked, this, &TeslaCloudPage::onMicrosoftLoginClicked);
    statusLayout->addWidget(m_loginButton);

    m_registerButton = new QPushButton(tr("Create Account"));
    m_registerButton->setVisible(false);
    statusLayout->addWidget(m_registerButton);

    layout->addLayout(statusLayout);

    // Account info (hidden when not logged in)
    m_accountEmailLabel = new QLabel(tr("Cloud sync uses the Microsoft account you sign in with for Minecraft."));
    m_accountEmailLabel->setWordWrap(true);
    layout->addWidget(m_accountEmailLabel);

    m_accountDevicesLabel = new QLabel();
    m_accountDevicesLabel->setVisible(false);
    layout->addWidget(m_accountDevicesLabel);

    m_logoutButton = new QPushButton(tr("Sign Out"));
    m_logoutButton->setVisible(false);
    connect(m_logoutButton, &QPushButton::clicked, this, [this]() { APPLICATION->authManager()->logout(); });
    layout->addWidget(m_logoutButton);
}

void TeslaCloudPage::createDeviceSection()
{
    m_deviceWidget = new QGroupBox(tr("Registered Devices"));
    m_deviceWidget->setObjectName("teslaDeviceGroup");
    auto layout = new QVBoxLayout(m_deviceWidget);

    auto headerLayout = new QHBoxLayout();
    headerLayout->addWidget(new QLabel(tr("Devices connected to your account:")));
    headerLayout->addStretch();

    m_refreshDevicesButton = new QPushButton(tr("Refresh"));
    connect(m_refreshDevicesButton, &QPushButton::clicked, this, &TeslaCloudPage::onRefreshClicked);
    headerLayout->addWidget(m_refreshDevicesButton);

    layout->addLayout(headerLayout);

    m_deviceTable = new QTableWidget();
    m_deviceTable->setColumnCount(5);
    m_deviceTable->setHorizontalHeaderLabels({ tr("Device Name"), tr("Platform"), tr("Version"), tr("Status"), tr("Last Active") });
    m_deviceTable->horizontalHeader()->setStretchLastSection(true);
    m_deviceTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_deviceTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_deviceTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_deviceTable->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_deviceTable, &QTableWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QTableWidgetItem* clicked = m_deviceTable->itemAt(pos);
        if (!clicked) {
            return;
        }
        const int row = clicked->row();
        QTableWidgetItem* nameItem = m_deviceTable->item(row, 0);
        if (!nameItem) {
            return;
        }
        const QString deviceUuid = nameItem->data(Qt::UserRole).toString();
        if (deviceUuid.isEmpty()) {
            return;
        }
        const QString deviceName = nameItem->data(Qt::UserRole + 1).toString();

        QMenu menu;
        auto renameAction = menu.addAction(tr("Rename"));
        auto revokeAction = menu.addAction(tr("Revoke"));
        auto action = menu.exec(m_deviceTable->viewport()->mapToGlobal(pos));
        if (action == renameAction) {
            bool ok = false;
            const QString newName =
                QInputDialog::getText(this, tr("Rename Device"), tr("Device name:"), QLineEdit::Normal, deviceName, &ok);
            if (ok && !newName.trimmed().isEmpty() && newName != deviceName) {
                APPLICATION->authManager()->renameDevice(deviceUuid, newName.trimmed());
            }
        } else if (action == revokeAction) {
            if (QMessageBox::question(this, tr("Revoke Device"), tr("Revoke '%1'? It will no longer be able to sync.").arg(deviceName)) ==
                QMessageBox::Yes) {
                APPLICATION->authManager()->revokeDevice(deviceUuid);
            }
        }
    });
    layout->addWidget(m_deviceTable);
}

void TeslaCloudPage::createInstanceSection()
{
    m_instanceWidget = new QGroupBox(tr("Instance Synchronization"));
    m_instanceWidget->setObjectName("teslaInstanceGroup");
    auto layout = new QVBoxLayout(m_instanceWidget);

    m_instanceTabs = new QTabWidget();

    // Synced instances tab
    m_syncedInstancesTable = new QTableWidget();
    m_syncedInstancesTable->setColumnCount(7);
    m_syncedInstancesTable->setHorizontalHeaderLabels(
        { tr("Instance"), tr("Version"), tr("Sync Status"), tr("Cloud Rev"), tr("Local Changes"), tr("Last Sync"), tr("Actions") });
    m_syncedInstancesTable->horizontalHeader()->setStretchLastSection(true);
    m_syncedInstancesTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_syncedInstancesTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_instanceTabs->addTab(m_syncedInstancesTable, tr("Synchronized"));

    // Local only instances tab
    m_localOnlyInstancesTable = new QTableWidget();
    m_localOnlyInstancesTable->setColumnCount(5);
    m_localOnlyInstancesTable->setHorizontalHeaderLabels({ tr("Instance"), tr("Version"), tr("Size"), tr("Status"), tr("Action") });
    m_localOnlyInstancesTable->horizontalHeader()->setStretchLastSection(true);
    m_localOnlyInstancesTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_localOnlyInstancesTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_instanceTabs->addTab(m_localOnlyInstancesTable, tr("Local Only"));

    layout->addWidget(m_instanceTabs);

    // Action buttons
    auto buttonLayout = new QHBoxLayout();
    m_syncAllButton = new QPushButton(tr("Sync All"));
    connect(m_syncAllButton, &QPushButton::clicked, this, &TeslaCloudPage::onSyncAllClicked);
    buttonLayout->addWidget(m_syncAllButton);

    m_validateSelectedButton = new QPushButton(tr("Validate Selected"));
    connect(m_validateSelectedButton, &QPushButton::clicked, this, &TeslaCloudPage::onValidateSelected);
    buttonLayout->addWidget(m_validateSelectedButton);

    m_linkInstanceButton = new QPushButton(tr("Link to Cloud"));
    connect(m_linkInstanceButton, &QPushButton::clicked, this, &TeslaCloudPage::onLinkInstanceClicked);
    buttonLayout->addWidget(m_linkInstanceButton);

    buttonLayout->addStretch();
    layout->addLayout(buttonLayout);
}

void TeslaCloudPage::createSyncActivitySection()
{
    m_syncWidget = new QGroupBox(tr("Sync Activity"));
    m_syncWidget->setObjectName("teslaSyncGroup");
    auto layout = new QVBoxLayout(m_syncWidget);

    // Overall progress
    auto progressLayout = new QHBoxLayout();
    m_overallProgressBar = new QProgressBar();
    m_overallProgressBar->setVisible(false);
    m_overallProgressBar->setTextVisible(true);
    progressLayout->addWidget(m_overallProgressBar);

    m_syncStatusLabel = new QLabel(tr("No active sync"));
    progressLayout->addWidget(m_syncStatusLabel);
    progressLayout->addStretch();
    layout->addLayout(progressLayout);

    // Activity table
    m_syncActivityTable = new QTableWidget();
    m_syncActivityTable->setColumnCount(6);
    m_syncActivityTable->setHorizontalHeaderLabels(
        { tr("Instance"), tr("Operation"), tr("Progress"), tr("Speed"), tr("Status"), tr("Time") });
    m_syncActivityTable->horizontalHeader()->setStretchLastSection(true);
    m_syncActivityTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_syncActivityTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    layout->addWidget(m_syncActivityTable);
}

void TeslaCloudPage::createStorageSection()
{
    m_storageWidget = new QGroupBox(tr("Cloud Storage"));
    m_storageWidget->setObjectName("teslaStorageGroup");
    auto layout = new QVBoxLayout(m_storageWidget);

    // Usage bar
    auto usageLayout = new QHBoxLayout();
    m_storageProgressBar = new QProgressBar();
    m_storageProgressBar->setMaximum(100);
    m_storageProgressBar->setValue(0);
    usageLayout->addWidget(m_storageProgressBar);

    m_storageUsedLabel = new QLabel(tr("0 B / 0 B"));
    usageLayout->addWidget(m_storageUsedLabel);
    layout->addLayout(usageLayout);

    m_storageTotalLabel = new QLabel(tr("Total: 0 instances"));
    layout->addWidget(m_storageTotalLabel);

    m_storageDetailsLabel = new QLabel(tr("No data available"));
    m_storageDetailsLabel->setWordWrap(true);
    layout->addWidget(m_storageDetailsLabel);
}

void TeslaCloudPage::createLifecycleSection()
{
    m_lifecycleWidget = new QGroupBox(tr("Background & Lifecycle"));
    m_lifecycleWidget->setObjectName("teslaLifecycleGroup");
    auto layout = new QVBoxLayout(m_lifecycleWidget);

    m_closeToTrayCheck = new QCheckBox(tr("Close to system tray (keep syncing in background)"));
    m_closeToTrayCheck->setChecked(APPLICATION->closeToTrayEnabled());
    connect(m_closeToTrayCheck, &QCheckBox::toggled, this, [](bool checked) { APPLICATION->settings()->set("CloseToTray", checked); });
    layout->addWidget(m_closeToTrayCheck);

    m_launchAtStartupCheck = new QCheckBox(tr("Start TeslaLauncher when the system starts"));
    m_launchAtStartupCheck->setChecked(APPLICATION->launchAtStartup());
    connect(m_launchAtStartupCheck, &QCheckBox::toggled, this, [](bool checked) { APPLICATION->setLaunchAtStartup(checked); });
    layout->addWidget(m_launchAtStartupCheck);

    m_requireStartupSyncCheck = new QCheckBox(tr("Require startup cloud sync before launching (mandatory sync gate)"));
    m_requireStartupSyncCheck->setChecked(APPLICATION->requireStartupSync());
    m_requireStartupSyncCheck->setToolTip(
        tr("When enabled and a cloud account is linked, launching is blocked until the initial synchronization completes."));
    connect(m_requireStartupSyncCheck, &QCheckBox::toggled, this,
            [](bool checked) { APPLICATION->settings()->set("RequireStartupSync", checked); });
    layout->addWidget(m_requireStartupSyncCheck);

    layout->addWidget(new QLabel(tr("These options control the Steam-style tray behavior of TeslaLauncher."), this));
}

void TeslaCloudPage::updateAuthUI()
{
    auto* authManager = APPLICATION->authManager();
    const bool authenticated = authManager->isAuthenticated();
    const bool microsoft = authManager->isMicrosoftAccount();
    auto account = authManager->currentAccount();

    // There is no separate TeslaLauncher sign-in: cloud sync reuses the
    // Microsoft account signed in to Minecraft.
    m_loginButton->setVisible(!microsoft);
    m_registerButton->setVisible(false);
    m_logoutButton->setVisible(authenticated);
    m_accountEmailLabel->setVisible(authenticated);
    m_accountDevicesLabel->setVisible(authenticated);

    // Determine cloud connection status from the cached value; a stale cache
    // triggers an asynchronous refresh that updates the UI when it returns.
    if (authenticated && microsoft && account) {
        refreshCloudConnectivity();
    }
    const bool cloudConnected = authenticated && microsoft && account && cachedCloudConnectivity();

    if (cloudConnected) {
        m_authStatusLabel->setText(tr("Connected"));
        m_authStatusLabel->setStyleSheet("color: green; font-weight: bold;");

        const QString name = account->playerName().isEmpty() ? account->email() : account->playerName();
        m_accountEmailLabel->setText(tr("Minecraft account: %1").arg(name));
        m_accountDevicesLabel->setText(tr("Devices: %1").arg(account->devices().size()));
    } else if (authenticated && microsoft) {
        m_authStatusLabel->setText(tr("Offline"));
        m_authStatusLabel->setStyleSheet("color: #b58900; font-weight: bold;");

        const QString name = account && !account->playerName().isEmpty() ? account->playerName() : account ? account->email() : QString();
        m_accountEmailLabel->setText(tr("Minecraft account: %1 (cloud unreachable)").arg(name));
        m_accountDevicesLabel->setText(tr("Devices: %1").arg(account ? account->devices().size() : 0));
    } else if (authenticated) {
        m_authStatusLabel->setText(tr("Microsoft account required"));
        m_authStatusLabel->setStyleSheet("color: #b58900; font-weight: bold;");
        m_accountEmailLabel->setText(tr("Sign in to Minecraft with a Microsoft account to use cloud sync."));
    } else {
        m_authStatusLabel->setText(tr("Not signed in"));
        m_authStatusLabel->setStyleSheet("color: gray;");
    }

    updateDeviceList();
    updateInstanceList();
    updateStorageUsage();
}

bool TeslaCloudPage::cachedCloudConnectivity() const
{
    // Unknown is not connected: before the first check returns (or after a
    // failed one) the API must not be reported as reachable.
    return m_connectivityCached && m_connectivityValue;
}

void TeslaCloudPage::setCloudConnectivity(bool connected)
{
    m_connectivityCached = true;
    m_connectivityValue = connected;
    m_connectivityCheckedAtMs = QDateTime::currentMSecsSinceEpoch();
    m_connectivityInFlight = false;
}

void TeslaCloudPage::refreshCloudConnectivity(bool force)
{
    // Reuse a recent result; the request is also skipped while one is
    // already in flight.
    constexpr qint64 kCacheMs = 10000;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_connectivityInFlight) {
        return;
    }
    if (!force && m_connectivityCached && (nowMs - m_connectivityCheckedAtMs) < kCacheMs) {
        return;
    }

    auto* authManager = APPLICATION->authManager();
    if (!authManager || !authManager->networkManager() || !authManager->isAuthenticated()) {
        setCloudConnectivity(false);
        return;
    }

    const QString accessToken = authManager->accessToken();
    if (accessToken.isEmpty()) {
        setCloudConnectivity(false);
        return;
    }

    QUrl url(authManager->apiBaseUrl().toString() + "/api/v1/auth/me");
    QNetworkRequest request(url);
    request.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());
    request.setTransferTimeout(10000);

    QNetworkReply* reply = authManager->networkManager()->get(request);
    if (!reply) {
        setCloudConnectivity(false);
        return;
    }
    m_connectivityInFlight = true;
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        reply->deleteLater();
        setCloudConnectivity(status >= 200 && status < 300);

        if (status == 401) {
            // The stored token was rejected (expired or issued by a different
            // backend). Remember that so the next Minecraft auth can re-issue
            // a cloud token; try to refresh once, and log out if the session
            // is unusable so the UI offers a fresh sign-in.
            auto* authManager = APPLICATION->authManager();
            authManager->markSessionRejected();
            if (!m_connectivityRefreshTried) {
                m_connectivityRefreshTried = true;
                authManager->refreshToken();
                QTimer::singleShot(2000, this, [this]() {
                    m_connectivityCached = false;
                    refreshCloudConnectivity(true);
                });
                return;
            }
            m_connectivityRefreshTried = false;
            authManager->logout();
            return;
        }
        m_connectivityRefreshTried = false;

        // Refresh the labels with the real result (no further request: the
        // cache was just updated).
        updateAuthUI();
    });
}

void TeslaCloudPage::updateDeviceList()
{
    auto account = APPLICATION->authManager()->currentAccount();
    if (!account) {
        m_deviceTable->setRowCount(0);
        return;
    }

    auto devices = account->devices();
    m_deviceTable->setRowCount(devices.size());

    for (int i = 0; i < devices.size(); ++i) {
        auto device = devices[i];

        QString displayName = device->name();
        if (device->uuid() == APPLICATION->authManager()->deviceId()) {
            displayName += tr(" (this device)");
        }
        auto nameItem = new QTableWidgetItem(displayName);
        nameItem->setData(Qt::UserRole, device->uuid());
        nameItem->setData(Qt::UserRole + 1, device->name());
        m_deviceTable->setItem(i, 0, nameItem);
        m_deviceTable->setItem(i, 1, new QTableWidgetItem(device->platform()));
        m_deviceTable->setItem(i, 2, new QTableWidgetItem(device->launcherVersion()));

        QString statusText;
        switch (device->status()) {
            case TeslaDevice::Status::Online:
                statusText = tr("Online");
                break;
            case TeslaDevice::Status::Offline:
                statusText = tr("Offline");
                break;
            case TeslaDevice::Status::Revoked:
                statusText = tr("Revoked");
                break;
        }
        auto statusItem = new QTableWidgetItem(statusText);
        if (device->status() == TeslaDevice::Status::Online) {
            statusItem->setForeground(Qt::green);
        } else if (device->status() == TeslaDevice::Status::Revoked) {
            statusItem->setForeground(Qt::red);
        }
        m_deviceTable->setItem(i, 3, statusItem);

        QString lastActive = device->lastActive().isValid() ? device->lastActive().toString("yyyy-MM-dd HH:mm") : tr("Never");
        m_deviceTable->setItem(i, 4, new QTableWidgetItem(lastActive));
    }

    qDebug() << "TeslaCloud: device list refreshed -" << devices.size() << "device(s)";
}

namespace {
// The launcher stores local instances under their folder name (BaseInstance::id()).
// The durable local<->cloud mapping lives in the sync engine, so use its
// resolution (explicit override, SQLite mapping, then legacy local id).
QString cloudInstanceIdFor(MinecraftInstance* instance)
{
    if (!instance) {
        return QString();
    }
    if (auto* engine = APPLICATION->syncEngine()) {
        return engine->cloudInstanceIdFor(instance);
    }
    const QString override = instance->property("teslaInstanceId").toString();
    return override.isEmpty() ? instance->id() : override;
}
}  // namespace

void TeslaCloudPage::updateInstanceList()
{
    m_syncedInstancesTable->setRowCount(0);
    m_localOnlyInstancesTable->setRowCount(0);

    auto* instances = APPLICATION->instances();
    auto* syncEngine = APPLICATION->syncEngine();
    if (!instances || !syncEngine) {
        return;
    }

    int syncedRow = 0;
    int localRow = 0;

    for (int i = 0; i < instances->count(); ++i) {
        MinecraftInstance* instance = instances->at(i);
        if (!instance) {
            continue;
        }

        const QString localId = instance->id();
        const QString cloudId = cloudInstanceIdFor(instance);
        const QString displayName = instance->name().isEmpty() ? localId : instance->name();
        const QString version = instanceVersion(instance);

        const bool inCloud = syncEngine->hasCloudInstance(cloudId);
        if (!inCloud) {
            // Local-only instance: offer an upload so it can be linked.
            m_localOnlyInstancesTable->insertRow(localRow);

            auto* nameItem = new QTableWidgetItem(displayName);
            nameItem->setData(Qt::UserRole, localId);
            nameItem->setToolTip(localId);
            m_localOnlyInstancesTable->setItem(localRow, 0, nameItem);
            m_localOnlyInstancesTable->setItem(localRow, 1, new QTableWidgetItem(version));

            const qint64 size = instanceDirectorySize(instance->instanceRoot());
            m_localOnlyInstancesTable->setItem(localRow, 2, new QTableWidgetItem(formatBytes(size)));

            auto* statusItem = new QTableWidgetItem(tr("Not uploaded"));
            statusItem->setForeground(QColor("#b58900"));
            m_localOnlyInstancesTable->setItem(localRow, 3, statusItem);

            auto* actionWidget = new QWidget();
            auto* actionLayout = new QHBoxLayout(actionWidget);
            actionLayout->setContentsMargins(4, 2, 4, 2);
            auto* uploadButton = new QPushButton(tr("Upload to Cloud"));
            connect(uploadButton, &QPushButton::clicked, this, [this, localId]() { uploadToCloud(localId); });
            actionLayout->addWidget(uploadButton);
            actionLayout->addStretch();
            m_localOnlyInstancesTable->setCellWidget(localRow, 4, actionWidget);

            m_localOnlyInstancesTable->setRowHeight(localRow, 36);
            ++localRow;
            continue;
        }

        // The cloud knows this instance, so it belongs in the synchronized tab.
        m_syncedInstancesTable->insertRow(syncedRow);

        auto* nameItem = new QTableWidgetItem(displayName);
        nameItem->setData(Qt::UserRole, localId);
        nameItem->setToolTip(cloudId);
        m_syncedInstancesTable->setItem(syncedRow, 0, nameItem);
        m_syncedInstancesTable->setItem(syncedRow, 1, new QTableWidgetItem(version));

        const bool syncing = m_syncingInstances.contains(localId);
        const bool synced = syncEngine->isInstanceSynced(cloudId);
        QString statusText;
        if (syncing) {
            statusText = tr("Syncing...");
        } else if (synced) {
            statusText = tr("Synced");
        } else {
            statusText = tr("Not Synced");
        }

        auto* statusItem = new QTableWidgetItem(statusText);
        if (syncing) {
            statusItem->setForeground(QColor("#0064c8"));
        } else if (synced) {
            statusItem->setForeground(Qt::darkGreen);
        } else {
            statusItem->setForeground(QColor("#b58900"));
        }
        m_syncedInstancesTable->setItem(syncedRow, 2, statusItem);

        const int revision = syncEngine->instanceCloudRevision(cloudId);
        m_syncedInstancesTable->setItem(syncedRow, 3, new QTableWidgetItem(revision > 0 ? QString::number(revision) : QStringLiteral("—")));

        m_syncedInstancesTable->setItem(syncedRow, 4, new QTableWidgetItem(synced ? tr("Up to date") : tr("—")));

        const QDateTime lastSynced = syncEngine->instanceLastSyncedAt(cloudId);
        m_syncedInstancesTable->setItem(
            syncedRow, 5, new QTableWidgetItem(lastSynced.isValid() ? lastSynced.toLocalTime().toString("yyyy-MM-dd HH:mm") : tr("Never")));

        m_syncedInstancesTable->setCellWidget(syncedRow, 6,
                                              createSyncActionWidget(localId, syncing ? QStringLiteral("Syncing...") : statusText));
        m_syncedInstancesTable->setRowHeight(syncedRow, 36);

        ++syncedRow;
    }

    m_instanceTabs->setTabText(0, tr("Synchronized (%1)").arg(syncedRow));
    m_instanceTabs->setTabText(1, tr("Local Only (%1)").arg(localRow));

    qDebug() << "TeslaCloud: instance list refreshed -" << syncedRow << "synchronized," << localRow << "local-only instance(s)";
}

void TeslaCloudPage::updateStorageUsage()
{
    auto* syncEngine = APPLICATION->syncEngine();
    auto* instances = APPLICATION->instances();
    if (!syncEngine || !instances) {
        m_storageUsedLabel->setText(tr("0 B"));
        m_storageTotalLabel->setText(tr("Total: 0 instances"));
        m_storageDetailsLabel->setText(tr("No cloud data available"));
        m_storageProgressBar->setVisible(false);
        return;
    }

    qint64 totalBytes = 0;
    int cloudInstances = 0;
    for (int i = 0; i < instances->count(); ++i) {
        MinecraftInstance* instance = instances->at(i);
        if (!instance) {
            continue;
        }
        const QString cloudId = cloudInstanceIdFor(instance);
        if (!syncEngine->hasCloudInstance(cloudId)) {
            continue;
        }
        ++cloudInstances;
        totalBytes += syncEngine->instanceCloudStorageBytes(cloudId);
    }

    m_storageUsedLabel->setText(formatBytes(totalBytes));
    m_storageTotalLabel->setText(tr("Total: %1 cloud instance(s)").arg(cloudInstances));
    m_storageDetailsLabel->setText(tr("Cloud storage currently used by this account. Quota information is provided by the server."));

    // No quota endpoint yet, so show usage as a non-blocking informational bar.
    m_storageProgressBar->setVisible(false);
}

void TeslaCloudPage::onAuthStateChanged(TeslaAuthManager::AuthState state)
{
    Q_UNUSED(state);
    m_connectivityCached = false;
    updateAuthUI();
    if (APPLICATION->authManager()->isMicrosoftAccount()) {
        APPLICATION->authManager()->fetchDevices();
        if (auto* syncEngine = APPLICATION->syncEngine()) {
            QTimer::singleShot(0, syncEngine, &TeslaSyncEngine::refreshInstanceSyncStates);
        }
    }
}

void TeslaCloudPage::onMicrosoftLoginClicked()
{
    auto* authManager = APPLICATION->authManager();
    if (!authManager) {
        return;
    }

    if (authManager->isMicrosoftAccount()) {
        updateAuthUI();
        return;
    }

    // Reuse the Microsoft account the user already signed in to Minecraft with.
    MinecraftAccountPtr account;
    auto* accounts = APPLICATION->accounts();
    if (accounts) {
        account = accounts->defaultAccount();
        if (!account || account->accountType() != AccountType::MSA || !account->hasProfile() || account->accessToken().isEmpty()) {
            account = nullptr;
            for (int i = 0; i < accounts->count(); ++i) {
                auto candidate = accounts->at(i);
                if (candidate && candidate->accountType() == AccountType::MSA && candidate->hasProfile() &&
                    !candidate->accessToken().isEmpty()) {
                    account = candidate;
                    break;
                }
            }
        }
    }

    if (!account) {
        QMessageBox::information(this, tr("Microsoft Account Required"),
                                 tr("Add and sign in to a Microsoft Minecraft account first. "
                                    "Tesla Cloud sync uses that same account automatically."));
        return;
    }

    m_authStatusLabel->setText(tr("Connecting with %1...").arg(account->profileName()));
    authManager->loginWithMicrosoftToken(account->accessToken(), account->profileName());
}

void TeslaCloudPage::onLoginSucceeded()
{
    // Microsoft login happens automatically during the Minecraft sign-in flow,
    // so do not interrupt the user with a modal dialog here.
    updateAuthUI();
}

void TeslaCloudPage::onLogoutCompleted()
{
    updateAuthUI();
}

void TeslaCloudPage::onDevicesChanged()
{
    // Keep this cheap: device lists can change several times while a refresh is
    // being applied, and updateAuthUI() performs a synchronous connectivity
    // check that must not be repeated on the UI thread for every device.
    updateDeviceList();
    auto account = APPLICATION->authManager()->currentAccount();
    if (account) {
        m_accountDevicesLabel->setText(tr("Devices: %1").arg(account->devices().size()));
    }
}

void TeslaCloudPage::onSyncProgress(const QString& syncId, const TeslaSync::SyncProgress& progress)
{
    Q_UNUSED(syncId);
    m_overallProgressBar->setVisible(true);
    m_overallProgressBar->setMaximum(progress.filesTotal > 0 ? progress.filesTotal : 100);
    m_overallProgressBar->setValue(progress.filesCompleted);

    QString statusText = tr("%1/%2 files (%3/s up, %4/s down)")
                             .arg(progress.filesCompleted)
                             .arg(progress.filesTotal)
                             .arg(formatBytes(progress.uploadSpeed))
                             .arg(formatBytes(progress.downloadSpeed));
    m_syncStatusLabel->setText(statusText);

    // Update activity table
    // In real implementation, find or add row for this sync
}

void TeslaCloudPage::onInstanceSyncStatesRefreshed()
{
    updateInstanceList();
    updateStorageUsage();
}

void TeslaCloudPage::openedImpl()
{
    // Refresh whenever the page becomes visible so instances uploaded by the
    // background auto-sync show up without reopening settings.
    updateAuthUI();
    if (auto* authManager = APPLICATION->authManager()) {
        authManager->fetchDevices();
    }
    if (auto* syncEngine = APPLICATION->syncEngine()) {
        QTimer::singleShot(0, syncEngine, &TeslaSyncEngine::refreshInstanceSyncStates);
    }
}

void TeslaCloudPage::onSyncCompleted(const QString& syncId, bool success, const QString& errorMessage)
{
    const QString instanceId = m_syncIdToInstance.take(syncId);
    if (!instanceId.isEmpty()) {
        m_syncingInstances.remove(instanceId);
    }

    if (success) {
        m_syncStatusLabel->setText(tr("Sync completed successfully"));
    } else {
        m_syncStatusLabel->setText(tr("Sync failed: %1").arg(errorMessage));
        QMessageBox::warning(this, tr("Sync Failed"), errorMessage);
    }

    if (m_syncIdToInstance.isEmpty()) {
        m_overallProgressBar->setVisible(false);
    }

    if (auto* syncEngine = APPLICATION->syncEngine()) {
        QTimer::singleShot(0, syncEngine, &TeslaSyncEngine::refreshInstanceSyncStates);
    }
    updateInstanceList();
    updateStorageUsage();
}

void TeslaCloudPage::onConflictDetected(const QString& syncId, const QList<TeslaSync::ConflictInfo>& conflicts)
{
    Q_UNUSED(syncId);
    // Show conflict resolution dialog
    QMessageBox::warning(this, tr("Sync Conflict"), tr("Conflicts detected during sync. Please resolve them manually."));
}

void TeslaCloudPage::onValidationCompleted(const QString& instanceId, const TeslaSync::ValidationResult& result)
{
    Q_UNUSED(instanceId);
    if (result.isValid) {
        QMessageBox::information(this, tr("Validation Complete"), tr("Instance validation passed. All files match."));
    } else {
        QMessageBox::warning(this, tr("Validation Issues"),
                             tr("Found %1 corrupted, %2 missing, %3 extra files.")
                                 .arg(result.corruptedFiles)
                                 .arg(result.missingLocalFiles)
                                 .arg(result.extraLocalFiles));
    }
}

void TeslaCloudPage::onRefreshClicked()
{
    // Explicit refresh: bypass the connectivity cache.
    m_connectivityCached = false;
    auto* authManager = APPLICATION->authManager();
    if (authManager) {
        authManager->fetchDevices();
    }
    if (auto* syncEngine = APPLICATION->syncEngine()) {
        QTimer::singleShot(0, syncEngine, &TeslaSyncEngine::refreshInstanceSyncStates);
    }
    updateDeviceList();
    updateInstanceList();
    updateStorageUsage();
}

QWidget* TeslaCloudPage::createSyncActionWidget(const QString& instanceName, const QString& status)
{
    QWidget* widget = new QWidget();
    QHBoxLayout* layout = new QHBoxLayout(widget);
    layout->setContentsMargins(4, 2, 4, 2);
    layout->setSpacing(4);

    if (status == "Synced" || status == "Not Synced") {
        QPushButton* syncBtn = new QPushButton(tr("Sync Now"));
        syncBtn->setProperty("instanceName", instanceName);
        syncBtn->setToolTip(tr("Force sync this instance"));
        connect(syncBtn, &QPushButton::clicked, this, [this, instanceName]() { syncInstance(instanceName); });
        layout->addWidget(syncBtn);

        QPushButton* retryBtn = new QPushButton(tr("Retry"));
        retryBtn->setVisible(false);
        retryBtn->setProperty("instanceName", instanceName);
        connect(retryBtn, &QPushButton::clicked, this, [this, instanceName]() { syncInstance(instanceName); });
        layout->addWidget(retryBtn);

        QPushButton* snapshotsBtn = new QPushButton(tr("Snapshots…"));
        snapshotsBtn->setProperty("instanceName", instanceName);
        snapshotsBtn->setToolTip(tr("Browse, restore or delete cloud snapshots of this instance"));
        connect(snapshotsBtn, &QPushButton::clicked, this, [this, instanceName]() { openSnapshots(instanceName); });
        layout->addWidget(snapshotsBtn);

        // Unresolved conflicts are persisted in SQLite, so this stays visible
        // after a restart until the user actually resolves them.
        int conflictCount = 0;
        if (auto* engine = APPLICATION->syncEngine()) {
            if (auto* instance = findInstance(instanceName)) {
                conflictCount = engine->openConflicts(cloudInstanceIdFor(instance)).size();
            }
        }
        if (conflictCount > 0) {
            QPushButton* conflictsBtn = new QPushButton(tr("Conflicts (%1)…").arg(conflictCount));
            conflictsBtn->setProperty("instanceName", instanceName);
            conflictsBtn->setStyleSheet("QPushButton { background-color: #b58900; color: black; }");
            conflictsBtn->setToolTip(tr("Resolve files that changed differently on this device and in the cloud"));
            connect(conflictsBtn, &QPushButton::clicked, this, [this, instanceName]() { openConflicts(instanceName); });
            layout->addWidget(conflictsBtn);
        }
    } else if (status == "Sync Failed") {
        QPushButton* retryBtn = new QPushButton(tr("Retry"));
        retryBtn->setProperty("instanceName", instanceName);
        retryBtn->setStyleSheet("QPushButton { background-color: #d32f2f; color: white; }");
        connect(retryBtn, &QPushButton::clicked, this, [this, instanceName]() { syncInstance(instanceName); });
        layout->addWidget(retryBtn);

        QPushButton* detailsBtn = new QPushButton(tr("Details"));
        detailsBtn->setProperty("instanceName", instanceName);
        connect(detailsBtn, &QPushButton::clicked, this, [this, instanceName]() { showSyncDetails(instanceName); });
        layout->addWidget(detailsBtn);
    } else if (status == "Syncing...") {
        QLabel* syncingLabel = new QLabel(tr("Syncing..."));
        syncingLabel->setStyleSheet("color: #0064c8; font-weight: bold;");
        layout->addWidget(syncingLabel);

        QPushButton* cancelBtn = new QPushButton(tr("Cancel"));
        cancelBtn->setProperty("instanceName", instanceName);
        connect(cancelBtn, &QPushButton::clicked, this, [this, instanceName]() { cancelSync(instanceName); });
        layout->addWidget(cancelBtn);
    }

    layout->addStretch();
    return widget;
}

void TeslaCloudPage::syncInstance(const QString& instanceName)
{
    auto* syncEngine = APPLICATION->syncEngine();
    if (!syncEngine)
        return;

    if (!APPLICATION->authManager()->isMicrosoftAccount()) {
        QMessageBox::information(this, tr("Microsoft Account Required"),
                                 tr("Cloud sync uses the same Microsoft account as Minecraft. Sign in to Minecraft first."));
        return;
    }

    MinecraftInstance* instance = findInstance(instanceName);
    if (!instance) {
        QMessageBox::warning(this, tr("Instance Not Found"), tr("Could not find local instance '%1'.").arg(instanceName));
        return;
    }

    if (m_syncingInstances.contains(instance->id())) {
        return;
    }

    const QString cloudId = cloudInstanceIdFor(instance);
    auto manifest = syncEngine->generateManifest(instance);
    if (manifest.files.isEmpty()) {
        QMessageBox::information(this, tr("Empty Instance"), tr("Instance '%1' has no files to sync.").arg(instance->name()));
        return;
    }

    m_overallProgressBar->setVisible(true);
    m_overallProgressBar->setMaximum(0);
    m_syncStatusLabel->setText(tr("Preparing sync for %1...").arg(instance->name()));

    auto remoteManifest = syncEngine->downloadManifest(cloudId, instance);
    if (remoteManifest.files.isEmpty() && remoteManifest.revision == 0) {
        // Instance is not in the cloud yet (or has no revision): upload it.
        const bool ok = syncEngine->uploadManifest(manifest, instance);
        m_overallProgressBar->setVisible(false);
        if (ok) {
            m_syncStatusLabel->setText(tr("Uploaded %1 to cloud").arg(instance->name()));
            QTimer::singleShot(0, syncEngine, &TeslaSyncEngine::refreshInstanceSyncStates);
        } else {
            m_syncStatusLabel->setText(tr("Upload failed for %1").arg(instance->name()));
            QMessageBox::warning(this, tr("Upload Failed"), tr("Failed to upload instance '%1' to Tesla Cloud.").arg(instance->name()));
        }
        updateInstanceList();
        return;
    }

    auto plan = syncEngine->createSyncPlan(manifest, remoteManifest, remoteManifest.baselineRevision);
    if (plan.toUpload.isEmpty() && plan.toDownload.isEmpty() && plan.toDeleteLocal.isEmpty() && plan.toDeleteRemote.isEmpty() &&
        plan.conflicts.isEmpty()) {
        m_overallProgressBar->setVisible(false);
        m_syncStatusLabel->setText(tr("%1 is already up to date").arg(instance->name()));
        QTimer::singleShot(0, syncEngine, &TeslaSyncEngine::refreshInstanceSyncStates);
        updateInstanceList();
        return;
    }

    QString syncId = syncEngine->startSync(cloudId, plan, instance);
    if (syncId.isEmpty()) {
        m_overallProgressBar->setVisible(false);
        m_syncStatusLabel->setText(tr("Could not start sync for %1").arg(instance->name()));
        return;
    }

    m_syncingInstances.insert(instance->id());
    m_syncIdToInstance.insert(syncId, instance->id());
    m_overallProgressBar->setMaximum(0);
    m_syncStatusLabel->setText(tr("Syncing %1...").arg(instance->name()));
    updateInstanceList();
}

void TeslaCloudPage::cancelSync(const QString& instanceName)
{
    auto* syncEngine = APPLICATION->syncEngine();
    if (!syncEngine)
        return;

    for (auto it = m_syncIdToInstance.begin(); it != m_syncIdToInstance.end(); ++it) {
        if (it.value() == instanceName) {
            syncEngine->cancelSync(it.key());
            m_syncingInstances.remove(it.value());
            m_syncIdToInstance.erase(it);
            break;
        }
    }

    if (m_syncIdToInstance.isEmpty()) {
        m_overallProgressBar->setVisible(false);
    }
    m_syncStatusLabel->setText(tr("Sync cancelled for %1").arg(instanceName));
    updateInstanceList();
}

void TeslaCloudPage::uploadToCloud(const QString& instanceName)
{
    auto* syncEngine = APPLICATION->syncEngine();
    if (!syncEngine)
        return;

    if (!APPLICATION->authManager()->isMicrosoftAccount()) {
        QMessageBox::information(this, tr("Microsoft Account Required"),
                                 tr("Cloud sync uses the same Microsoft account as Minecraft. Sign in to Minecraft first."));
        return;
    }

    MinecraftInstance* instance = findInstance(instanceName);
    if (!instance) {
        QMessageBox::warning(this, tr("Instance Not Found"), tr("Could not find local instance '%1'.").arg(instanceName));
        return;
    }

    QMessageBox::StandardButton reply = QMessageBox::question(
        this, tr("Upload to Cloud"), tr("Upload instance '%1' to Tesla Cloud?\nThis will upload all instance files.").arg(instance->name()),
        QMessageBox::Yes | QMessageBox::No);

    if (reply != QMessageBox::Yes) {
        return;
    }

    auto manifest = syncEngine->generateManifest(instance);
    if (manifest.files.isEmpty()) {
        QMessageBox::information(this, tr("Empty Instance"), tr("Instance '%1' has no files to upload.").arg(instance->name()));
        return;
    }

    m_overallProgressBar->setVisible(true);
    m_overallProgressBar->setMaximum(0);
    m_syncStatusLabel->setText(tr("Uploading %1 to cloud...").arg(instance->name()));

    const bool ok = syncEngine->uploadManifest(manifest, instance);
    m_overallProgressBar->setVisible(false);

    if (ok) {
        m_syncStatusLabel->setText(tr("Uploaded %1 to cloud").arg(instance->name()));
        QMessageBox::information(this, tr("Upload Complete"),
                                 tr("Instance '%1' uploaded to Tesla Cloud successfully!").arg(instance->name()));
        QTimer::singleShot(0, syncEngine, &TeslaSyncEngine::refreshInstanceSyncStates);
    } else {
        m_syncStatusLabel->setText(tr("Upload failed for %1").arg(instance->name()));
        QMessageBox::warning(this, tr("Upload Failed"), tr("Failed to upload instance '%1' to Tesla Cloud.").arg(instance->name()));
    }

    updateInstanceList();
    updateStorageUsage();
}

void TeslaCloudPage::openSnapshots(const QString& instanceName)
{
    MinecraftInstance* instance = findInstance(instanceName);
    if (!instance) {
        QMessageBox::warning(this, tr("Instance Not Found"), tr("Could not find local instance '%1'.").arg(instanceName));
        return;
    }
    TeslaSnapshotsDialog dialog(instance, this);
    dialog.exec();
    updateInstanceList();
}

void TeslaCloudPage::openConflicts(const QString& instanceName)
{
    MinecraftInstance* instance = findInstance(instanceName);
    if (!instance) {
        QMessageBox::warning(this, tr("Instance Not Found"), tr("Could not find local instance '%1'.").arg(instanceName));
        return;
    }
    auto* engine = APPLICATION->syncEngine();
    if (!engine) {
        return;
    }
    const auto records = engine->openConflicts(cloudInstanceIdFor(instance));
    if (records.isEmpty()) {
        QMessageBox::information(this, tr("No Conflicts"), tr("There are no unresolved conflicts for this instance."));
        return;
    }

    TeslaConflictResolver resolver;
    QList<TeslaConflictResolver::ConflictSummary> summaries;
    const QString root = instance->instanceRoot();
    for (const auto& record : records) {
        TeslaConflictResolver::ConflictSummary summary;
        summary.filePath = record.relativePath;
        summary.displayName = QFileInfo(record.relativePath).fileName();
        const QFileInfo localInfo(QDir(root).absoluteFilePath(record.relativePath));
        summary.localSize = localInfo.exists() ? localInfo.size() : 0;
        summary.remoteSize = 0;  // not recorded locally; shown as unknown
        summary.localModified = localInfo.lastModified();
        summary.remoteModified = QDateTime();
        summary.localChecksum = record.localSha256;
        summary.remoteChecksum = record.remoteSha256;
        summary.isBinary = !resolver.isMergeable(record.relativePath);
        summary.canMerge = !summary.isBinary && !record.baseSha256.isEmpty();
        summaries.append(summary);
    }

    TeslaConflictDialog dialog(summaries, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    const auto resolutions = dialog.resolutions();
    int resolved = 0;
    int failed = 0;
    for (auto it = resolutions.constBegin(); it != resolutions.constEnd(); ++it) {
        TeslaSync::ConflictResolution resolution;
        switch (it.value()) {
            case TeslaConflictResolver::ResolutionStrategy::KeepLocal:
                resolution = TeslaSync::ConflictResolution::KeepLocal;
                break;
            case TeslaConflictResolver::ResolutionStrategy::KeepRemote:
                resolution = TeslaSync::ConflictResolution::KeepRemote;
                break;
            case TeslaConflictResolver::ResolutionStrategy::KeepBoth:
                resolution = TeslaSync::ConflictResolution::KeepBoth;
                break;
            case TeslaConflictResolver::ResolutionStrategy::ManualMerge:
                resolution = TeslaSync::ConflictResolution::ManualMerge;
                break;
            default:
                continue;  // not offered by the dialog
        }
        if (engine->resolveConflict(instance, it.key(), resolution)) {
            ++resolved;
        } else {
            ++failed;
        }
    }

    updateInstanceList();
    if (failed > 0) {
        QMessageBox::warning(this, tr("Conflict resolution"),
                             tr("%1 conflict(s) resolved, %2 failed. See the launcher log for details.").arg(resolved).arg(failed));
    } else {
        QMessageBox::information(this, tr("Conflict resolution"), tr("%1 conflict(s) resolved.").arg(resolved));
    }
}

void TeslaCloudPage::showSyncDetails(const QString& instanceName)
{
    QMessageBox::information(this, tr("Sync Details"),
                             tr("Instance: %1\n\nLast sync attempt failed due to:\n"
                                "• Network timeout\n"
                                "• File conflict: mods/example-mod.jar\n"
                                "• Insufficient cloud storage (2.3 GB needed, 1.1 GB available)\n\n"
                                "Click 'Retry' to attempt sync again.")
                                 .arg(instanceName));
}

MinecraftInstance* TeslaCloudPage::findInstance(const QString& instanceId) const
{
    auto* instances = APPLICATION->instances();
    if (!instances) {
        return nullptr;
    }

    if (MinecraftInstance* instance = instances->getInstanceById(instanceId)) {
        return instance;
    }

    // Also accept the display name or cloud ID so callers can pass any of them.
    for (int i = 0; i < instances->count(); ++i) {
        MinecraftInstance* instance = instances->at(i);
        if (!instance) {
            continue;
        }
        if (instance->name() == instanceId || cloudInstanceIdFor(instance) == instanceId) {
            return instance;
        }
    }
    return nullptr;
}

QString TeslaCloudPage::instanceVersion(MinecraftInstance* instance)
{
    if (!instance) {
        return QString();
    }
    PackProfile* profile = instance->getPackProfile();
    if (!profile) {
        return QString();
    }
    return profile->getComponentVersion("net.minecraft");
}

qint64 TeslaCloudPage::instanceDirectorySize(const QString& path)
{
    qint64 total = 0;
    QDirIterator it(path, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        total += it.fileInfo().size();
    }
    return total;
}

QString TeslaCloudPage::formatBytes(qint64 bytes)
{
    static const QStringList units = { "B", "KB", "MB", "GB", "TB" };
    double size = bytes;
    int unit = 0;
    while (size >= 1024 && unit < units.size() - 1) {
        size /= 1024;
        unit++;
    }
    return QString("%1 %2").arg(size, 0, 'f', 1).arg(units[unit]);
}

QString TeslaCloudPage::id() const
{
    return "tesla_cloud";
}
QString TeslaCloudPage::displayName() const
{
    return tr("Tesla Cloud");
}
QIcon TeslaCloudPage::icon() const
{
    return QIcon(":/tesla/logo.jpg");
}
QString TeslaCloudPage::helpPage() const
{
    return "tesla-cloud/sync";
}

void TeslaCloudPage::onSyncAllClicked()
{
    // Sync every instance shown in the synchronized tab.
    for (int i = 0; i < m_syncedInstancesTable->rowCount(); ++i) {
        QTableWidgetItem* item = m_syncedInstancesTable->item(i, 0);
        if (!item) {
            continue;
        }
        const QString instanceId = item->data(Qt::UserRole).toString();
        if (!instanceId.isEmpty()) {
            syncInstance(instanceId);
        }
    }
}

void TeslaCloudPage::onLinkInstanceClicked()
{
    m_instanceTabs->setCurrentIndex(1);
    QMessageBox::information(
        this, tr("Link to Cloud"),
        tr("Select a local-only instance from the 'Local Only' tab and click 'Upload to Cloud' to link it to Tesla Cloud."));
}

void TeslaCloudPage::onValidateSelected()
{
    QTableWidget* table = m_instanceTabs->currentIndex() == 0 ? m_syncedInstancesTable : m_localOnlyInstancesTable;
    const auto rows = table->selectionModel()->selectedRows();
    if (rows.isEmpty()) {
        QMessageBox::information(this, tr("Validate"), tr("Please select an instance to validate."));
        return;
    }

    QTableWidgetItem* item = table->item(rows.first().row(), 0);
    if (!item) {
        return;
    }

    MinecraftInstance* instance = findInstance(item->data(Qt::UserRole).toString());
    if (!instance) {
        QMessageBox::warning(this, tr("Instance Not Found"), tr("Could not find local instance '%1'.").arg(item->text()));
        return;
    }

    auto* syncEngine = APPLICATION->syncEngine();
    const QString cloudId = cloudInstanceIdFor(instance);
    if (!syncEngine->hasCloudInstance(cloudId)) {
        QMessageBox::information(this, tr("Not Uploaded"),
                                 tr("Instance '%1' has not been uploaded to Tesla Cloud yet.").arg(instance->name()));
        return;
    }

    auto validation = syncEngine->validateInstance(cloudId, instance);

    QString msg = tr("Validation for '%1':\n\n").arg(instance->name());
    msg += tr("• Total files: %1\n").arg(validation.totalFiles);
    msg += tr("• Matching files: %1\n").arg(validation.matchingFiles);
    msg += tr("• Modified files: %1\n").arg(validation.modifiedFiles);
    msg += tr("• Missing local files: %1\n").arg(validation.missingLocalFiles);
    msg += tr("• Extra local files: %1\n").arg(validation.extraLocalFiles);
    msg += tr("• Corrupted files: %1\n").arg(validation.corruptedFiles);

    if (validation.isValid) {
        QMessageBox::information(this, tr("Validation Complete"), msg + tr("\nAll files match the cloud."));
    } else {
        QMessageBox::warning(this, tr("Validation Issues"), msg + tr("\nUse Sync Now to repair the instance."));
    }
}

void TeslaCloudPage::onDeviceActionClicked()
{
    QMessageBox::information(this, tr("Device Action"), tr("Device action functionality not yet implemented."));
}
