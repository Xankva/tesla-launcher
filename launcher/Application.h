// SPDX-License-Identifier: GPL-3.0-only
/*
 *  Prism Launcher - Minecraft Launcher
 *  Copyright (C) 2022 Sefa Eyeoglu <contact@scrumplex.net>
 *  Copyright (C) 2022 Tayou <git@tayou.org>
 *  Copyright (C) 2023 TheKodeToad <TheKodeToad@proton.me>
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
 *
 * This file incorporates work covered by the following copyright and
 * permission notice:
 *
 *      Copyright 2013-2021 MultiMC Contributors
 *
 *      Licensed under the Apache License, Version 2.0 (the "License");
 *      you may not use this file except in compliance with the License.
 *      You may obtain a copy of the License at
 *
 *          http://www.apache.org/licenses/LICENSE-2.0
 *
 *      Unless required by applicable law or agreed to in writing, software
 *      distributed under the License is distributed on an "AS IS" BASIS,
 *      WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *      See the License for the specific language governing permissions and
 *      limitations under the License.
 */

#pragma once

#include <memory>

#include <QApplication>
#include <QDateTime>
#include <QDebug>
#include <QFlag>
#include <QIcon>
#include <QMutex>
#include <QSet>
#include <QUrl>

#include "QObjectPtr.h"

#include "minecraft/auth/MinecraftAccount.h"

class LaunchController;
class LocalPeer;
class InstanceWindow;
class MainWindow;
class ViewLogWindow;
class GenericPageProvider;
class QFile;
class HttpMetaCache;
namespace Meta {
class Index;
class MetadataResolver;
}  // namespace Meta
class SettingsObject;
class InstanceList;
class AccountList;
class IconList;
class QNetworkAccessManager;
class JavaInstallList;
class ExternalUpdater;
class BaseProfilerFactory;
class BaseDetachedToolFactory;
class TranslationsModel;
class ITheme;
class ThemeManager;
class IconTheme;
class BaseInstance;
class MinecraftInstance;
class TeslaAuthManager;
class TeslaSyncEngine;

namespace TeslaSync {
class TrayManager;
class BackgroundSyncManager;
class ExitWaitDialog;
class LocalSyncDatabase;
}  // namespace TeslaSync

class TeslaPlaytimeSync;

class LogModel;

struct MinecraftTarget;
class MinecraftAccount;

namespace Meta {
class Index;
}

#if defined(APPLICATION)
#undef APPLICATION
#endif
#define APPLICATION (static_cast<Application*>(QCoreApplication::instance()))

// Used for checking if is a test
#if defined(APPLICATION_DYN)
#undef APPLICATION_DYN
#endif
#define APPLICATION_DYN (dynamic_cast<Application*>(QCoreApplication::instance()))

class Application : public QApplication {
    Q_OBJECT
   public:
    enum Status : std::uint8_t { StartingUp, Failed, Succeeded, Initialized };

    enum Capability : std::uint8_t {
        None = 0U,

        SupportsMSA = 1U << 0U,
        SupportsFlame = 1U << 1U,
        SupportsGameMode = 1U << 2U,
        SupportsMangoHud = 1U << 3U,
    };
    Q_DECLARE_FLAGS(Capabilities, Capability)

   public:
    Application(int& argc, char** argv);
    ~Application() override;

    bool event(QEvent* event) override;

    SettingsObject* settings() const { return m_settings.get(); }

    static QIcon logo();

    ThemeManager* themeManager() { return m_themeManager.get(); }

    ExternalUpdater* updater() { return m_updater.get(); }

    void triggerUpdateCheck();

    TranslationsModel* translations();

    JavaInstallList* javalist();

    InstanceList* instances() const { return m_instances.get(); }

    TeslaAuthManager* authManager() const { return m_authManager.get(); }
    TeslaSyncEngine* syncEngine() const { return m_syncEngine.get(); }

    //! System tray integration (may be unavailable on some sessions).
    TeslaSync::TrayManager* trayManager() const { return m_trayManager.get(); }
    //! Continuous background synchronization engine.
    TeslaSync::BackgroundSyncManager* backgroundSync() const { return m_backgroundSync.get(); }
    //! Cross-device playtime tracking and synchronization.
    ::TeslaPlaytimeSync* playtimeSync() const { return m_playtimeSync.get(); }

    //! Close-to-tray behavior is on by default and user-configurable.
    bool closeToTrayEnabled() const;
    //! Start with the operating system session (tray-first lifecycle).
    bool launchAtStartup() const;
    //! Installs/removes the OS autostart entry (Linux XDG autostart,
    //! Windows registry Run key).
    void setLaunchAtStartup(bool enabled);
    //! True while an exit drain is in progress (no new sync work accepted).
    bool isExiting() const { return m_exitDraining; }

    //! Hard library gate: launching is blocked until the startup
    //! synchronization completes (when enabled and a cloud account exists).
    bool libraryBlocked() const;
    //! Whether the startup synchronization gate is enabled (settings).
    bool requireStartupSync() const;

    //! Graceful exit: stop accepting work, drain pending uploads/commits and
    //! quit. Returns false when the user cancelled the exit request.
    bool requestExit(int exitCode = 0);

    IconList* icons() const { return m_icons.get(); }

    AccountList* accounts() const { return m_accounts.get(); }

    Status status() const { return m_status; }

    const QMap<QString, std::shared_ptr<BaseProfilerFactory>>& profilers() const { return m_profilers; }

    void updateProxySettings(const QString& proxyTypeStr, const QString& addr, int port, const QString& user, const QString& password);

    QNetworkAccessManager* network();

    HttpMetaCache* metacache();

    Meta::Index* metadataIndex();

    Meta::MetadataResolver* metadataResolver();

    void updateCapabilities();

    void detectLibraries();

    /*!
     * Finds and returns the full path to a jar file.
     * Returns a null-string if it could not be found.
     */
    QString getJarPath(const QString& jarFile);

    QString getMSAClientID();
    QString getFlameAPIKey();
    QString getModrinthAPIToken();
    QString getUserAgent();

    /// this is the root of the 'installation'. Used for automatic updates
    const QString& root() { return m_rootPath; }

    /// the data path the application is using
    const QString& dataRoot() { return m_dataPath; }

    /// the java installed path the application is using
    QString javaPath();

    bool isPortable() const { return m_portable; }

    Capabilities capabilities() const { return m_capabilities; }

    /*!
     * Opens a json file using either a system default editor, or, if not empty, the editor
     * specified in the settings
     */
    bool openJsonEditor(const QString& filename);

    InstanceWindow* showInstanceWindow(MinecraftInstance* instance, const QString& page = QString());
    MainWindow* showMainWindow(bool minimized = false);
    ViewLogWindow* showLogWindow();

    void updateIsRunning(bool running);
    bool updatesAreAllowed() const;

    void ShowGlobalSettings(class QWidget* parent, QString openPage = QString());

    bool updaterEnabled();
    static QString updaterBinaryName();

    static QUrl normalizeImportUrl(const QString& url);

   signals:
    void updateAllowedChanged(bool status);
    void globalSettingsAboutToOpen();
    void globalSettingsApplied();
    int currentCatChanged(int index);

    void oauthReplyRecieved(QVariantMap);

    // Tesla Cloud sync lifecycle signals
    void instanceLaunched(const QString& instanceId);
    void instanceClosed(const QString& instanceId);

#ifdef Q_OS_MACOS
    void clickedOnDock();
#endif

   public slots:
    bool launch(MinecraftInstance* instance,
                LaunchMode mode = LaunchMode::Normal,
                std::shared_ptr<MinecraftTarget> targetToJoin = nullptr,
                shared_qobject_ptr<MinecraftAccount> accountToUse = nullptr,
                const QString& offlineName = QString());
    bool kill(BaseInstance* instance);
    static void closeCurrentWindow();

   private slots:
    void on_windowClose();
    void messageReceived(const QByteArray& message);
    void controllerFinished();

   private:
    static bool handleDataMigration(const QString& currentData, const QString& oldData, const QString& name, const QString& configFile);
    bool createSetupWizard();
    void performMainStartupAction();
    //! Startup pull: synchronize every instance with the cloud before the
    //! library becomes fully usable. Failures are surfaced, not fatal.
    void performStartupSync();
    //! Ensure cloud-known instances exist locally (server is source of truth).
    void reconcileCloudInstances();

    // sets the fatal error message and m_status to Failed.
    void showFatalErrorMessage(const QString& title, const QString& content);

   private:
    void addRunningInstance();
    void subRunningInstance();
    bool shouldExitNow() const;

    // Tesla Cloud sync lifecycle
    void onInstanceLaunched(const QString& instanceId);
    void onInstanceClosed(const QString& instanceId);
    bool hasPendingSyncs() const;
    QSet<QString> m_pendingSyncIds;
    mutable QMutex m_pendingSyncMutex;

   private:
    QHash<QString, int> m_qsaveResources;
    mutable QMutex m_qsaveResourcesMutex;

   private:
    std::unique_ptr<QNetworkAccessManager> m_network;

    std::unique_ptr<ExternalUpdater> m_updater;
    std::unique_ptr<AccountList> m_accounts;

    std::unique_ptr<HttpMetaCache> m_metacache;
    std::unique_ptr<Meta::Index> m_metadataIndex;
    std::unique_ptr<Meta::MetadataResolver> m_metadataResolver;

    std::unique_ptr<SettingsObject> m_settings;
    std::unique_ptr<InstanceList> m_instances;
    std::unique_ptr<IconList> m_icons;
    std::unique_ptr<JavaInstallList> m_javalist;
    std::unique_ptr<TranslationsModel> m_translations;
    std::unique_ptr<GenericPageProvider> m_globalSettingsProvider;
    std::unique_ptr<ThemeManager> m_themeManager;
    std::unique_ptr<TeslaAuthManager> m_authManager;
    std::unique_ptr<TeslaSyncEngine> m_syncEngine;
    //! local instance id -> cloud (Tesla) instance id, for add/remove propagation.
    QHash<QString, QString> m_cloudIdByLocalId;
    std::unique_ptr<TeslaSync::TrayManager> m_trayManager;
    std::unique_ptr<TeslaSync::BackgroundSyncManager> m_backgroundSync;
    std::unique_ptr<::TeslaPlaytimeSync> m_playtimeSync;
    std::unique_ptr<TeslaSync::LocalSyncDatabase> m_localSyncDatabase;
    TeslaSync::ExitWaitDialog* m_exitDialog = nullptr;
    bool m_exitDraining = false;
    int m_exitCode = 0;

    // Startup synchronization gate bookkeeping.
    bool m_startupSyncDone = false;
    int m_startupSyncOutstanding = 0;
    int m_startupSyncFailures = 0;
    QTimer* m_startupRetryTimer = nullptr;
    //! Debounces backend refresh of per-instance sync states.
    bool m_syncStateRefreshScheduled = false;

   private:
    //! Concludes the startup synchronization gate (tray status + retry timer).
    void finishStartupSync(bool success);

    QMap<QString, std::shared_ptr<BaseProfilerFactory>> m_profilers;

    QString m_rootPath;
    QString m_dataPath;
    Status m_status = Application::StartingUp;
    Capabilities m_capabilities;
    bool m_portable = false;

#ifdef Q_OS_MACOS
    Qt::ApplicationState m_prevAppState = Qt::ApplicationInactive;
#endif

    // main state variables
    size_t m_openWindows = 0;
    size_t m_runningInstances = 0;
    bool m_updateRunning = false;

    // main window, if any
    MainWindow* m_mainWindow = nullptr;

    // log window, if any
    ViewLogWindow* m_viewLogWindow = nullptr;

    // peer launcher instance connector - used to implement single instance launcher and signalling
    LocalPeer* m_peerInstance = nullptr;

   public:
    QString m_detectedGLFWPath;
    QString m_detectedOpenALPath;
    QString m_detectedSDLPath;
    QString m_instanceIdToLaunch;
    QString m_serverToJoin;
    QString m_worldToJoin;
    QString m_profileToUse;
    bool m_launchOffline = false;
    QString m_offlineName;
    bool m_liveCheck = false;
    QList<QUrl> m_urlsToImport;
    QString m_instanceIdToShowWindowOf;
    bool m_showMainWindow = false;
    bool m_startMinimized = false;
    std::unique_ptr<QFile> logFile;
    std::unique_ptr<LogModel> logModel;

   public:
    void addQSavePath(const QString&);
    void removeQSavePath(const QString&);
    bool checkQSavePath(const QString&);
};
