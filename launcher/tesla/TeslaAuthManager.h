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
 *
 * This file incorporates work covered by the following copyright and
 * permission notice:
 *
 *      Copyright 2022-2026 Prism Launcher Contributors
 *      Copyright 2021-2022 PolyMC Contributors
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

#include <atomic>

#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <functional>
#include <memory>

class TeslaAccount;
class QNetworkAccessManager;
class QNetworkReply;

class TeslaAuthManager : public QObject {
    Q_OBJECT
   public:
    enum class AuthState { Unauthenticated, Authenticating, Authenticated, TokenExpired, Error };
    Q_ENUM(AuthState)

    enum class AuthError {
        NoError,
        NetworkError,
        InvalidCredentials,
        EmailNotVerified,
        TokenExpired,
        TokenRefreshFailed,
        AccountNotFound,
        DeviceRevoked,
        RateLimited,
        ServerError,
        UnknownError
    };
    Q_ENUM(AuthError)

    explicit TeslaAuthManager(QObject* parent = nullptr);
    virtual ~TeslaAuthManager() override;

    // Singleton access
    static TeslaAuthManager* instance();

    // Configuration
    void setApiBaseUrl(const QUrl& url) { m_apiBaseUrl = url; }
    QUrl apiBaseUrl() const { return m_apiBaseUrl; }

    // Current authentication state
    AuthState state() const { return m_state; }
    AuthError lastError() const { return m_lastError; }
    QString lastErrorString() const { return m_lastErrorString; }

    // Current account
    std::shared_ptr<TeslaAccount> currentAccount() const { return m_currentAccount; }
    // Virtual so tests can substitute a mock without network access.
    virtual bool isAuthenticated() const { return m_state == AuthState::Authenticated && m_currentAccount != nullptr; }
    //! True only when the active cloud account was created via Microsoft/Minecraft login.
    bool isMicrosoftAccount() const;
    QString accessToken() const;

    // Network access for authenticated API calls
    QNetworkAccessManager* networkManager() const { return m_networkManager; }

    // Device identification
    virtual QString deviceId() const { return m_deviceId; }
    //! Stable identity of this installation (persisted, independent of the
    //! hostname). Sent during device registration.
    QString installationId() const { return m_installationId; }
    QString deviceName() const { return m_deviceName; }
    QString platform() const { return m_platform; }

    // Ensure we have a valid access token (refresh if needed)
    bool ensureValidToken();

    //! True when the backend rejected the stored session (HTTP 401).
    //! Callers that observe a 401 mark it so the next Minecraft auth can
    //! transparently re-issue a cloud token instead of reusing a dead one.
    bool sessionRejected() const { return m_sessionRejected.load(); }
    void markSessionRejected() { m_sessionRejected = true; }
    void clearSessionRejected() { m_sessionRejected = false; }

    // Public API
    void initialize();
    void login(const QString& email, const QString& password);
    void registerAccount(const QString& email, const QString& password);
    void loginWithMicrosoftToken(const QString& accessToken, const QString& playerName);
    void logout();
    void refreshToken();
    void requestPasswordReset(const QString& email);
    void confirmPasswordReset(const QString& token, const QString& newPassword);
    void verifyEmail(const QString& token);

    // Device management
    void fetchDevices();
    void registerDevice(const QString& name, const QString& platform, const QString& launcherVersion);
    void updateDeviceHeartbeat();
    void revokeDevice(const QString& deviceUuid);
    void renameDevice(const QString& deviceUuid, const QString& newName);

    // Callbacks
    using AuthCallback = std::function<void(bool success, AuthError error, const QString& errorString)>;
    void setAuthStateCallback(AuthCallback callback) { m_authStateCallback = callback; }

   signals:
    void stateChanged(AuthState newState);
    void errorOccurred(AuthError error, const QString& errorString);
    void loginSucceeded();
    void loginFailed(AuthError error, const QString& errorString);
    void logoutCompleted();
    void tokenRefreshed();
    void tokenRefreshFailed(AuthError error, const QString& errorString);
    void accountChanged();
    void devicesChanged();

   private slots:
    void onNetworkReplyFinished(QNetworkReply* reply);

   private:
    void setState(AuthState newState);
    void setError(AuthError error, const QString& errorString);
    void clearError();
    void loadStoredCredentials();
    void saveCredentials();
    void clearStoredCredentials();

    QString generateDeviceId() const;
    QString getStoredDeviceId() const;
    void storeDeviceId(const QString& deviceId);

    void makeRequest(const QString& endpoint,
                     const QJsonObject& payload,
                     const QString& method = "POST",
                     const QString& action = QString());
    void makeAuthenticatedRequest(const QString& endpoint,
                                  const QJsonObject& payload,
                                  const QString& method = "POST",
                                  const QString& action = QString());
    QJsonObject createAuthPayload(const QString& email, const QString& password) const;
    void handleAuthResponse(QNetworkReply* reply, const QByteArray& responseData, bool isRegistration);
    void handleTokenRefreshResponse(QNetworkReply* reply, const QByteArray& responseData);
    void handleDeviceResponse(QNetworkReply* reply,
                              const QString& action,
                              const QJsonObject& requestPayload,
                              const QByteArray& responseData);
    void startDeviceHeartbeat();
    void stopDeviceHeartbeat();

    QUrl buildUrl(const QString& endpoint) const;

    static TeslaAuthManager* s_instance;

    QUrl m_apiBaseUrl;
    std::atomic<bool> m_sessionRejected{ false };
    QNetworkAccessManager* m_networkManager = nullptr;

    AuthState m_state = AuthState::Unauthenticated;
    AuthError m_lastError = AuthError::NoError;
    QString m_lastErrorString;

    std::shared_ptr<TeslaAccount> m_currentAccount;

    QString m_deviceId;
    QString m_installationId;
    QString m_deviceName;
    QString m_platform;

    AuthCallback m_authStateCallback;

    QTimer m_heartbeatTimer;

    // For tracking pending requests
    struct PendingRequest {
        QString endpoint;
        QString action;  // "login", "register", "refresh", "device_register", etc.
        QJsonObject payload;
    };
    QMap<QNetworkReply*, PendingRequest> m_pendingRequests;
};

Q_DECLARE_METATYPE(TeslaAuthManager::AuthState)
Q_DECLARE_METATYPE(TeslaAuthManager::AuthError)