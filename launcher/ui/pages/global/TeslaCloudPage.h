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

#pragma once

#include <QMap>
#include <QSet>
#include <QWidget>
#include "../../../tesla/TeslaAuthManager.h"
#include "../../../tesla/TeslaSyncEngine.h"
#include "ui/pages/BasePage.h"

class QTableWidget;
class QProgressBar;
class QLabel;
class QPushButton;
class QVBoxLayout;
class QHBoxLayout;
class QGroupBox;
class QTabWidget;
class MinecraftInstance;

class TeslaCloudPage : public QWidget, public BasePage {
    Q_OBJECT
   public:
    explicit TeslaCloudPage(QWidget* parent = nullptr);
    virtual ~TeslaCloudPage() override;

    // BasePage virtual methods
    QString id() const override;
    QString displayName() const override;
    QIcon icon() const override;
    QString helpPage() const override;
    bool apply() override { return true; }
    bool isRestartRequired() const { return false; }

    void openedImpl() override;

   signals:
    void syncRequested(const QString& instanceId);
    void validateRequested(const QString& instanceId);
    void repairRequested(const QString& instanceId);

   private slots:
    void onAuthStateChanged(TeslaAuthManager::AuthState state);
    void onMicrosoftLoginClicked();
    void onLoginSucceeded();
    void onLogoutCompleted();
    void onDevicesChanged();
    void onSyncProgress(const QString& syncId, const TeslaSync::SyncProgress& progress);
    void onSyncCompleted(const QString& syncId, bool success, const QString& errorMessage);
    void onIncrementalSyncCompleted(const QString& localInstanceId, const QString& cloudInstanceId, bool success,
                                    const QString& error);
    void onConflictDetected(const QString& syncId, const QList<TeslaSync::ConflictInfo>& conflicts);
    void onValidationCompleted(const QString& instanceId, const TeslaSync::ValidationResult& result);
    void onRefreshClicked();
    void onSyncAllClicked();
    void onLinkInstanceClicked();
    void onValidateSelected();
    void onDeviceActionClicked();
    void onInstanceSyncStatesRefreshed();

    // Sync actions
    QWidget* createSyncActionWidget(const QString& instanceName, const QString& status);
    void syncInstance(const QString& instanceName);
    void cancelSync(const QString& instanceName);
    void uploadToCloud(const QString& instanceName);
    void showSyncDetails(const QString& instanceName);
    void openSnapshots(const QString& instanceName);
    void openConflicts(const QString& instanceName);

   private:
    static QString formatBytes(qint64 bytes);
    // Connectivity is checked asynchronously: a blocking HTTP round-trip on
    // the UI thread froze the settings dialog whenever the cloud was slow.
    bool cachedCloudConnectivity() const;
    void refreshCloudConnectivity(bool force = false);
    void setCloudConnectivity(bool connected);
    bool m_connectivityCached = false;
    bool m_connectivityValue = false;
    bool m_connectivityInFlight = false;
    bool m_connectivityRefreshTried = false;
    qint64 m_connectivityCheckedAtMs = 0;
    MinecraftInstance* findInstance(const QString& instanceId) const;
    static QString instanceVersion(MinecraftInstance* instance);
    static qint64 instanceDirectorySize(const QString& path);

   private:
    void setupUI();
    void updateAuthUI();
    void updateDeviceList();
    void updateInstanceList();
    void updateStorageUsage();
    void createAuthSection();
    void createDeviceSection();
    void createInstanceSection();
    void createSyncActivitySection();
    void createStorageSection();
    void createLifecycleSection();

    // Auth section
    QWidget* m_authWidget = nullptr;
    QLabel* m_authStatusLabel = nullptr;
    QPushButton* m_loginButton = nullptr;
    QPushButton* m_registerButton = nullptr;
    QPushButton* m_logoutButton = nullptr;
    QLabel* m_accountEmailLabel = nullptr;
    QLabel* m_accountDevicesLabel = nullptr;

    // Device section
    QWidget* m_deviceWidget = nullptr;
    QTableWidget* m_deviceTable = nullptr;
    QPushButton* m_refreshDevicesButton = nullptr;

    // Instance section
    QWidget* m_instanceWidget = nullptr;
    QTabWidget* m_instanceTabs = nullptr;
    QTableWidget* m_syncedInstancesTable = nullptr;
    QTableWidget* m_localOnlyInstancesTable = nullptr;
    QPushButton* m_syncAllButton = nullptr;
    QPushButton* m_validateSelectedButton = nullptr;
    QPushButton* m_linkInstanceButton = nullptr;
    QMap<QString, QString> m_syncIdToInstance;  // syncId -> tesla instance id
    QSet<QString> m_syncingInstances;

    // Sync activity section
    QWidget* m_syncWidget = nullptr;
    QTableWidget* m_syncActivityTable = nullptr;
    QProgressBar* m_overallProgressBar = nullptr;
    QLabel* m_syncStatusLabel = nullptr;

    // Storage section
    QWidget* m_storageWidget = nullptr;
    QLabel* m_storageUsedLabel = nullptr;
    QLabel* m_storageTotalLabel = nullptr;

    // Lifecycle section
    QWidget* m_lifecycleWidget = nullptr;
    class QCheckBox* m_closeToTrayCheck = nullptr;
    class QCheckBox* m_launchAtStartupCheck = nullptr;
    class QCheckBox* m_requireStartupSyncCheck = nullptr;
    QProgressBar* m_storageProgressBar = nullptr;
    QLabel* m_storageDetailsLabel = nullptr;
};

using TeslaCloudPagePtr = std::shared_ptr<TeslaCloudPage>;