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

#include "TeslaAuthManager.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUuid>
#include "TeslaAccount.h"
#include "TeslaDevice.h"
#include "TeslaNetwork.h"

TeslaAuthManager* TeslaAuthManager::s_instance = nullptr;

TeslaAuthManager::TeslaAuthManager(QObject* parent) : QObject(parent)
{
    s_instance = this;

    // Set default API URL (can be overridden)
    m_apiBaseUrl = QUrl("https://teslalauncher-api.onrender.com");

    // Initialize network manager
    m_networkManager = new TeslaSync::TimeoutNetworkAccessManager(this);
    connect(m_networkManager, &QNetworkAccessManager::finished, this, &TeslaAuthManager::onNetworkReplyFinished);

    // Heartbeat keeps device online status accurate across dual-boot/crashes.
    m_heartbeatTimer.setInterval(60 * 1000);
    m_heartbeatTimer.setSingleShot(false);
    connect(&m_heartbeatTimer, &QTimer::timeout, this, [this]() {
        if (isAuthenticated()) {
            updateDeviceHeartbeat();
        }
    });

    // Load stored credentials and device ID
    loadStoredCredentials();

// Generate device info
// The backend only accepts a fixed set of platform identifiers. Derive the
// value from the target OS instead of QSysInfo::kernelType(), which returns
// values like "winnt" or "darwin" that the API rejects.
#if defined(Q_OS_WIN)
    m_platform = "windows";
#elif defined(Q_OS_MACOS)
    m_platform = "macos";
#elif defined(Q_OS_LINUX)
    m_platform = "linux";
#elif defined(Q_OS_FREEBSD)
    m_platform = "freebsd";
#elif defined(Q_OS_OPENBSD)
    m_platform = "openbsd";
#else
    m_platform = "linux";
#endif

    m_deviceName = QSysInfo::machineHostName();
    if (m_deviceName.isEmpty()) {
        m_deviceName = "TeslaLauncher Device";
    }
}

TeslaAuthManager::~TeslaAuthManager()
{
    s_instance = nullptr;
}

TeslaAuthManager* TeslaAuthManager::instance()
{
    return s_instance;
}

void TeslaAuthManager::initialize()
{
    // Tesla Cloud Sync uses the Microsoft account that is already signed in to
    // Minecraft. Restore a previous session first, then fall back to asking the
    // user to sign in through the normal Minecraft account flow.
    if (!m_currentAccount) {
        setState(AuthState::Unauthenticated);
        return;
    }

    if (m_currentAccount->isAccessTokenValid()) {
        setState(AuthState::Authenticated);
        emit accountChanged();
        fetchDevices();
        return;
    }

    if (m_currentAccount->isRefreshTokenValid()) {
        refreshToken();
        return;
    }

    setState(AuthState::TokenExpired);
}

bool TeslaAuthManager::isMicrosoftAccount() const
{
    return isAuthenticated() && m_currentAccount && m_currentAccount->authProvider() == QStringLiteral("microsoft") &&
           !m_currentAccount->msaUuid().isEmpty();
}

QString TeslaAuthManager::accessToken() const
{
    return m_currentAccount ? m_currentAccount->accessToken() : QString();
}

void TeslaAuthManager::login(const QString& email, const QString& password)
{
    if (email.isEmpty() || password.isEmpty()) {
        setError(AuthError::InvalidCredentials, "Email and password are required");
        return;
    }

    setState(AuthState::Authenticating);
    clearError();

    QJsonObject payload;
    payload["email"] = email;
    payload["password"] = password;

    makeRequest("/api/v1/auth/login", payload, "POST", "login");
}

void TeslaAuthManager::registerAccount(const QString& email, const QString& password)
{
    if (email.isEmpty() || password.isEmpty()) {
        setError(AuthError::InvalidCredentials, "Email and password are required");
        return;
    }

    if (password.length() < 8) {
        setError(AuthError::InvalidCredentials, "Password must be at least 8 characters");
        return;
    }

    setState(AuthState::Authenticating);
    clearError();

    QJsonObject payload;
    payload["email"] = email;
    payload["password"] = password;

    makeRequest("/api/v1/auth/register", payload, "POST", "register");
}

void TeslaAuthManager::startDeviceHeartbeat()
{
    if (!m_heartbeatTimer.isActive()) {
        m_heartbeatTimer.start();
    }
    updateDeviceHeartbeat();
}

void TeslaAuthManager::stopDeviceHeartbeat()
{
    m_heartbeatTimer.stop();
}

void TeslaAuthManager::logout()
{
    stopDeviceHeartbeat();

    // Best-effort: mark this device offline before dropping the session.
    // (On crash/forced kill this cannot run; server also derives offline from stale heartbeat.)
    if (m_currentAccount && m_currentAccount->isAccessTokenValid() && !m_deviceId.isEmpty()) {
        auto device = m_currentAccount->getDevice(m_deviceId);
        const QString uuid = device ? device->uuid() : m_deviceId;
        if (!uuid.isEmpty()) {
            QNetworkRequest request(buildUrl(QString("/api/v1/devices/%1/offline").arg(uuid)));
            request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
            request.setRawHeader("Authorization", QString("Bearer %1").arg(m_currentAccount->accessToken()).toUtf8());
            auto* reply = m_networkManager->post(request, QByteArray("{}"));
            connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
        }
    }

    // Best-effort: revoke the refresh-token family server-side so the session
    // cannot be resumed with a copied token. Access tokens are short-lived.
    if (m_currentAccount && !m_currentAccount->refreshToken().isEmpty() && m_currentAccount->isAccessTokenValid()) {
        QNetworkRequest request(buildUrl("/api/v1/auth/logout"));
        request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        request.setRawHeader("Authorization", QString("Bearer %1").arg(m_currentAccount->accessToken()).toUtf8());
        QJsonObject payload;
        payload["refresh_token"] = m_currentAccount->refreshToken();
        auto* reply = m_networkManager->post(request, QJsonDocument(payload).toJson(QJsonDocument::Compact));
        connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    }

    // Clear tokens from memory
    if (m_currentAccount) {
        m_currentAccount->setAccessToken("");
        m_currentAccount->setRefreshToken("");
    }

    // Clear stored credentials
    clearStoredCredentials();

    // Clear current account
    m_currentAccount.reset();

    setState(AuthState::Unauthenticated);
    emit logoutCompleted();
}

void TeslaAuthManager::refreshToken()
{
    if (!m_currentAccount || !m_currentAccount->isRefreshTokenValid()) {
        setError(AuthError::TokenRefreshFailed, "No valid refresh token available");
        logout();
        return;
    }

    setState(AuthState::Authenticating);

    QJsonObject payload;
    payload["refresh_token"] = m_currentAccount->refreshToken();

    makeRequest("/api/v1/auth/refresh", payload, "POST", "refresh");
}

bool TeslaAuthManager::ensureValidToken()
{
    if (!m_currentAccount) {
        return false;
    }

    // Token is still valid
    if (m_currentAccount->isAccessTokenValid()) {
        return true;
    }

    // Try to refresh
    if (m_currentAccount->isRefreshTokenValid()) {
        refreshToken();
        // Note: this is async, caller should wait for tokenRefreshed signal
        // For synchronous check, we return false and caller should retry
        return false;
    }

    // No valid refresh token either
    return false;
}

void TeslaAuthManager::loginWithMicrosoftToken(const QString& accessToken, const QString& playerName)
{
    if (accessToken.isEmpty()) {
        setError(AuthError::InvalidCredentials, "Microsoft access token is required");
        return;
    }

    setState(AuthState::Authenticating);
    clearError();

    QJsonObject payload;
    payload["token"] = accessToken;
    payload["provider"] = "microsoft";
    if (!playerName.isEmpty()) {
        payload["player_name"] = playerName;
    }

    makeRequest("/api/v1/auth/microsoft", payload, "POST", "microsoft_login");
}
void TeslaAuthManager::requestPasswordReset(const QString& email)
{
    if (email.isEmpty()) {
        setError(AuthError::InvalidCredentials, "Email is required");
        return;
    }

    QJsonObject payload;
    payload["email"] = email;

    makeRequest("/api/v1/auth/password-reset", payload);
}

void TeslaAuthManager::confirmPasswordReset(const QString& token, const QString& newPassword)
{
    if (token.isEmpty() || newPassword.isEmpty()) {
        setError(AuthError::InvalidCredentials, "Token and new password are required");
        return;
    }

    if (newPassword.length() < 8) {
        setError(AuthError::InvalidCredentials, "Password must be at least 8 characters");
        return;
    }

    QJsonObject payload;
    payload["token"] = token;
    payload["new_password"] = newPassword;

    makeRequest("/api/v1/auth/password-reset/confirm", payload);
}

void TeslaAuthManager::verifyEmail(const QString& token)
{
    if (token.isEmpty()) {
        setError(AuthError::InvalidCredentials, "Verification token is required");
        return;
    }

    QJsonObject payload;
    payload["token"] = token;

    makeRequest("/api/v1/auth/verify-email", payload);
}

void TeslaAuthManager::fetchDevices()
{
    if (!m_currentAccount) {
        return;
    }
    if (!m_currentAccount->isAccessTokenValid()) {
        // Token expired: try to refresh; the caller (page/UI) will refresh
        // again on the next state change or page open.
        if (m_currentAccount->isRefreshTokenValid()) {
            refreshToken();
        }
        return;
    }

    makeAuthenticatedRequest("/api/v1/devices/", QJsonObject(), "GET", "device_list");
}

void TeslaAuthManager::registerDevice(const QString& name, const QString& platform, const QString& launcherVersion)
{
    if (!m_currentAccount || !m_currentAccount->isAccessTokenValid()) {
        setError(AuthError::TokenExpired, "Not authenticated");
        return;
    }

    QString deviceName = name.isEmpty() ? m_deviceName : name;
    QString devicePlatform = platform.isEmpty() ? m_platform : platform;
    QString version = launcherVersion.isEmpty() ? QCoreApplication::applicationVersion() : launcherVersion;
    // applicationVersion() can contain a commit hash on a second line; the
    // device table expects a single short line.
    version = version.section('\n', 0, 0).trimmed();
    if (version.isEmpty()) {
        version = "unknown";
    }

    QJsonObject payload;
    payload["name"] = deviceName;
    payload["platform"] = devicePlatform;
    payload["launcher_version"] = version;
    payload["installation_id"] = m_installationId;
    // push_token can be added later for push notifications

    makeAuthenticatedRequest("/api/v1/devices/register", payload, "POST", "device_register");
}

void TeslaAuthManager::updateDeviceHeartbeat()
{
    if (!m_currentAccount || !m_currentAccount->isAccessTokenValid()) {
        return;
    }

    // Find current device
    auto device = m_currentAccount->getDevice(m_deviceId);
    if (!device) {
        return;
    }

    // Just update last_active via heartbeat endpoint
    QString endpoint = QString("/api/v1/devices/%1/heartbeat").arg(device->uuid());
    makeAuthenticatedRequest(endpoint, QJsonObject(), "POST", "device_heartbeat");
}

void TeslaAuthManager::revokeDevice(const QString& deviceUuid)
{
    if (!m_currentAccount || !m_currentAccount->isAccessTokenValid()) {
        setError(AuthError::TokenExpired, "Not authenticated");
        return;
    }

    QString endpoint = QString("/api/v1/devices/%1").arg(deviceUuid);
    QJsonObject payload;  // DELETE doesn't typically have body

    // We'll use a custom approach for DELETE
    QNetworkRequest request(buildUrl(endpoint));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setRawHeader("Authorization", QString("Bearer %1").arg(m_currentAccount->accessToken()).toUtf8());

    QNetworkReply* reply = m_networkManager->deleteResource(request);
    PendingRequest pending;
    pending.endpoint = endpoint;
    pending.action = "device_revoke";
    pending.payload["device_uuid"] = deviceUuid;
    m_pendingRequests[reply] = pending;
}

void TeslaAuthManager::renameDevice(const QString& deviceUuid, const QString& newName)
{
    if (!m_currentAccount || !m_currentAccount->isAccessTokenValid()) {
        setError(AuthError::TokenExpired, "Not authenticated");
        return;
    }

    if (newName.isEmpty()) {
        setError(AuthError::InvalidCredentials, "Device name cannot be empty");
        return;
    }

    QString endpoint = QString("/api/v1/devices/%1").arg(deviceUuid);
    QJsonObject payload;
    payload["name"] = newName;

    makeAuthenticatedRequest(endpoint, payload, "PATCH", "device_rename");
}

void TeslaAuthManager::onNetworkReplyFinished(QNetworkReply* reply)
{
    if (!reply) {
        return;
    }

    if (!m_pendingRequests.contains(reply)) {
        // Not our request (e.g. connectivity checks performed by callers with
        // their own reply lifetime). The caller owns and deletes it.
        return;
    }

    PendingRequest request = m_pendingRequests.take(reply);

    QByteArray responseData = reply->readAll();
    QJsonDocument doc = QJsonDocument::fromJson(responseData);
    QJsonObject response;
    if (!doc.isNull() && doc.isObject()) {
        response = doc.object();
    }

    int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    bool success = (statusCode >= 200 && statusCode < 300);
    if (!success) {
        qWarning() << "TeslaCloud: request to" << request.endpoint << "failed: code =" << statusCode << "networkError =" << reply->error()
                   << reply->errorString();
    }
    reply->deleteLater();

    if (request.action == "login" || request.action == "register" || request.action == "microsoft_login") {
        handleAuthResponse(reply, responseData, request.action == "register");
    } else if (request.action == "refresh") {
        handleTokenRefreshResponse(reply, responseData);
    } else if (request.action.startsWith("device_")) {
        handleDeviceResponse(reply, request.action, request.payload, responseData);
    } else if (request.action == "password_reset") {
        if (success) {
            emit errorOccurred(AuthError::NoError, "Password reset email sent");
        } else {
            setError(AuthError::ServerError, response["detail"].toString("Failed to request password reset"));
        }
    } else if (request.action == "password_reset_confirm") {
        if (success) {
            emit errorOccurred(AuthError::NoError, "Password reset successful");
        } else {
            setError(AuthError::ServerError, response["detail"].toString("Failed to confirm password reset"));
        }
    } else if (request.action == "verify_email") {
        if (success) {
            if (m_currentAccount) {
                m_currentAccount->setEmailVerified(true);
                saveCredentials();
            }
            emit errorOccurred(AuthError::NoError, "Email verified successfully");
        } else {
            setError(AuthError::ServerError, response["detail"].toString("Failed to verify email"));
        }
    }
}

void TeslaAuthManager::handleAuthResponse(QNetworkReply* reply, const QByteArray& responseData, bool isRegistration)
{
    Q_UNUSED(reply);
    Q_UNUSED(isRegistration);

    QJsonDocument doc = QJsonDocument::fromJson(responseData);
    QJsonObject response;
    if (!doc.isNull() && doc.isObject()) {
        response = doc.object();
    }

    int statusCode = reply ? reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() : 0;
    bool success = (statusCode >= 200 && statusCode < 300);

    if (!success) {
        QString errorDetail = response["detail"].toString("Authentication failed");
        AuthError error = AuthError::UnknownError;

        if (statusCode == 401) {
            error = AuthError::InvalidCredentials;
        } else if (statusCode == 403) {
            error = AuthError::EmailNotVerified;
        } else if (statusCode == 429) {
            error = AuthError::RateLimited;
        } else if (statusCode >= 500) {
            error = AuthError::ServerError;
        }

        setError(error, errorDetail);
        if (m_authStateCallback) {
            m_authStateCallback(false, error, errorDetail);
        }
        return;
    }

    // Success - create account object
    QString accessToken = response["access_token"].toString();
    QString refreshToken = response["refresh_token"].toString();
    int expiresIn = response["expires_in"].toInt(1800);  // Default 30 minutes

    if (accessToken.isEmpty() || refreshToken.isEmpty()) {
        setError(AuthError::ServerError, "Authentication response did not contain tokens");
        if (m_authStateCallback) {
            m_authStateCallback(false, AuthError::ServerError, m_lastErrorString);
        }
        return;
    }

    m_currentAccount = std::make_shared<TeslaAccount>();
    m_sessionRejected = false;
    m_currentAccount->setId(QString::number(response["id"].toInt()));
    m_currentAccount->setUuid(response["uuid"].toString());
    m_currentAccount->setEmail(response["email"].toString());
    m_currentAccount->setAuthProvider(response["auth_provider"].toString("email"));
    m_currentAccount->setMsaUuid(response["msa_uuid"].toString());
    m_currentAccount->setPlayerName(response["player_name"].toString());
    m_currentAccount->setEmailVerified(response["email_verified"].toBool(false));
    m_currentAccount->setAccessToken(accessToken);
    m_currentAccount->setRefreshToken(refreshToken);
    m_currentAccount->setAccessTokenExpiresAt(QDateTime::currentDateTime().addSecs(expiresIn));

    // Parse devices if present
    if (response.contains("devices") && response["devices"].isArray()) {
        QJsonArray devicesArray = response["devices"].toArray();
        for (const auto& deviceValue : devicesArray) {
            auto device = TeslaDevice::fromJson(deviceValue.toObject());
            if (device) {
                m_currentAccount->addDevice(device);
            }
        }
    }

    // Save credentials
    saveCredentials();

    setState(AuthState::Authenticated);
    clearError();
    emit loginSucceeded();
    emit accountChanged();

    // Populate the account's device list and register this machine if needed.
    fetchDevices();

    if (m_authStateCallback) {
        m_authStateCallback(true, AuthError::NoError, "");
    }
}

void TeslaAuthManager::handleTokenRefreshResponse(QNetworkReply* reply, const QByteArray& responseData)
{
    QJsonDocument doc = QJsonDocument::fromJson(responseData);
    QJsonObject response = doc.object();

    int statusCode = reply ? reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() : 0;
    bool success = (statusCode >= 200 && statusCode < 300);

    if (!success) {
        QString errorDetail = response["detail"].toString("Token refresh failed");
        AuthError error = AuthError::TokenRefreshFailed;

        if (statusCode == 401) {
            error = AuthError::TokenExpired;
        } else if (statusCode >= 500) {
            error = AuthError::ServerError;
        }

        setError(error, errorDetail);
        logout();  // Force logout on refresh failure
        emit tokenRefreshFailed(error, errorDetail);
        return;
    }

    // Success - update tokens
    QString accessToken = response["access_token"].toString();
    QString refreshToken = response["refresh_token"].toString();
    int expiresIn = response["expires_in"].toInt(1800);

    if (m_currentAccount) {
        m_currentAccount->setAccessToken(accessToken);
        m_currentAccount->setRefreshToken(refreshToken);
        m_currentAccount->setAccessTokenExpiresAt(QDateTime::currentDateTime().addSecs(expiresIn));
        saveCredentials();
    }

    setState(AuthState::Authenticated);
    emit tokenRefreshed();
    clearError();

    fetchDevices();
}

void TeslaAuthManager::handleDeviceResponse(QNetworkReply* reply,
                                            const QString& action,
                                            const QJsonObject& requestPayload,
                                            const QByteArray& responseData)
{
    Q_UNUSED(reply);
    QJsonDocument doc = QJsonDocument::fromJson(responseData);
    QJsonObject response = doc.object();

    int statusCode = reply ? reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() : 0;
    bool success = (statusCode >= 200 && statusCode < 300);

    if (!success) {
        QString errorDetail = response["detail"].toString("Device operation failed");
        setError(AuthError::ServerError, errorDetail);
        return;
    }

    if (action == "device_list" && m_currentAccount) {
        const QJsonArray devicesArray = response["devices"].toArray();
        m_currentAccount->clearDevices();

        bool foundCurrent = false;
        for (const auto& value : devicesArray) {
            auto device = TeslaDevice::fromJson(value.toObject());
            if (!device) {
                continue;
            }
            m_currentAccount->addDevice(device);

            const bool sameStoredId = !m_deviceId.isEmpty() && device->uuid() == m_deviceId;
            const bool sameMachine = device->name() == m_deviceName && device->platform() == m_platform;
            if (!device->isRevoked() && (sameStoredId || sameMachine)) {
                foundCurrent = true;
                if (m_deviceId != device->uuid()) {
                    m_deviceId = device->uuid();
                    storeDeviceId(m_deviceId);
                }
            }
        }

        saveCredentials();
        emit devicesChanged();

        if (foundCurrent) {
            startDeviceHeartbeat();
        } else {
            // First launch on this machine (or the registration was revoked):
            // create the device so it shows up in the account's device list.
            registerDevice(m_deviceName, m_platform, QCoreApplication::applicationVersion());
        }
    } else if (action == "device_register" && m_currentAccount) {
        auto device = TeslaDevice::fromJson(response);
        if (device) {
            m_currentAccount->addDevice(device);
            m_deviceId = device->uuid();
            storeDeviceId(m_deviceId);
            saveCredentials();
            emit devicesChanged();
            startDeviceHeartbeat();
        }
    } else if (action == "device_revoke") {
        QString deviceUuid = requestPayload["device_uuid"].toString();
        if (m_currentAccount && !deviceUuid.isEmpty()) {
            m_currentAccount->removeDevice(deviceUuid);
            saveCredentials();
            emit devicesChanged();
        }
    } else if (action == "device_rename") {
        auto device = TeslaDevice::fromJson(response);
        if (device && m_currentAccount) {
            m_currentAccount->removeDevice(device->uuid());
            m_currentAccount->addDevice(device);
            saveCredentials();
            emit devicesChanged();
        }
    }

    clearError();
}

void TeslaAuthManager::makeRequest(const QString& endpoint, const QJsonObject& payload, const QString& method, const QString& action)
{
    QUrl url = buildUrl(endpoint);
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

    QByteArray data = QJsonDocument(payload).toJson(QJsonDocument::Compact);

    QNetworkReply* reply = nullptr;
    if (method == "GET") {
        reply = m_networkManager->get(request);
    } else if (method == "POST") {
        reply = m_networkManager->post(request, data);
    } else if (method == "PATCH") {
        reply = m_networkManager->sendCustomRequest(request, "PATCH", data);
    } else if (method == "DELETE") {
        reply = m_networkManager->deleteResource(request);
    }

    if (reply) {
        m_pendingRequests[reply] = { endpoint, action, payload };
    }
}

void TeslaAuthManager::makeAuthenticatedRequest(const QString& endpoint,
                                                const QJsonObject& payload,
                                                const QString& method,
                                                const QString& action)
{
    if (!m_currentAccount || !m_currentAccount->isAccessTokenValid()) {
        setError(AuthError::TokenExpired, "Not authenticated or token expired");
        return;
    }

    QUrl url = buildUrl(endpoint);
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setRawHeader("Authorization", QString("Bearer %1").arg(m_currentAccount->accessToken()).toUtf8());

    QByteArray data = QJsonDocument(payload).toJson(QJsonDocument::Compact);

    QNetworkReply* reply = nullptr;
    if (method == "GET") {
        reply = m_networkManager->get(request);
    } else if (method == "POST") {
        reply = m_networkManager->post(request, data);
    } else if (method == "PATCH") {
        reply = m_networkManager->sendCustomRequest(request, "PATCH", data);
    } else if (method == "DELETE") {
        reply = m_networkManager->deleteResource(request);
    }

    if (reply) {
        m_pendingRequests[reply] = { endpoint, action, payload };
    }
}

QUrl TeslaAuthManager::buildUrl(const QString& endpoint) const
{
    QUrl url = m_apiBaseUrl;
    QString path = url.path();
    if (!path.endsWith('/')) {
        path += '/';
    }
    if (endpoint.startsWith('/')) {
        path += endpoint.mid(1);
    } else {
        path += endpoint;
    }
    url.setPath(path);
    return url;
}

void TeslaAuthManager::setState(AuthState newState)
{
    if (m_state != newState) {
        m_state = newState;
        emit stateChanged(newState);
    }
}

void TeslaAuthManager::setError(AuthError error, const QString& errorString)
{
    m_lastError = error;
    m_lastErrorString = errorString;
    emit errorOccurred(error, errorString);
}

void TeslaAuthManager::clearError()
{
    m_lastError = AuthError::NoError;
    m_lastErrorString.clear();
}

void TeslaAuthManager::loadStoredCredentials()
{
    QSettings settings;
    settings.beginGroup("TeslaAuth");

    QString email = settings.value("email").toString();
    QString refreshToken = settings.value("refreshToken").toString();
    QString accessToken = settings.value("accessToken").toString();
    QDateTime accessTokenExpiresAt = settings.value("accessTokenExpiresAt").toDateTime();
    QString accountUuid = settings.value("accountUuid").toString();
    QString accountId = settings.value("accountId").toString();
    QString authProvider = settings.value("authProvider").toString();
    QString msaUuid = settings.value("msaUuid").toString();
    QString playerName = settings.value("playerName").toString();
    bool emailVerified = settings.value("emailVerified", false).toBool();

    // Load device ID
    m_deviceId = settings.value("deviceId").toString();
    if (m_deviceId.isEmpty()) {
        m_deviceId = generateDeviceId();
        storeDeviceId(m_deviceId);
    }

    // Stable installation identity: a random UUID persisted once. Unlike the
    // hostname it survives renames, and unlike a hardware id it stays distinct
    // for cloned VMs or a second install on the same machine.
    m_installationId = settings.value("installationId").toString();
    if (m_installationId.isEmpty()) {
        m_installationId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        settings.setValue("installationId", m_installationId);
        settings.sync();
    }

    // Only restore if we have a refresh token and it might be valid
    if (!refreshToken.isEmpty() && !accountUuid.isEmpty() && accessTokenExpiresAt.isValid()) {
        m_currentAccount = std::make_shared<TeslaAccount>();
        m_currentAccount->setId(accountId);
        m_currentAccount->setUuid(accountUuid);
        m_currentAccount->setEmail(email);
        m_currentAccount->setAuthProvider(authProvider.isEmpty() && !msaUuid.isEmpty() ? "microsoft" : authProvider);
        m_currentAccount->setMsaUuid(msaUuid);
        m_currentAccount->setPlayerName(playerName);
        m_currentAccount->setEmailVerified(emailVerified);
        m_currentAccount->setRefreshToken(refreshToken);
        m_currentAccount->setAccessToken(accessToken);
        m_currentAccount->setAccessTokenExpiresAt(accessTokenExpiresAt);

        // Load devices
        int deviceCount = settings.beginReadArray("devices");
        for (int i = 0; i < deviceCount; ++i) {
            settings.setArrayIndex(i);
            auto device = std::make_shared<TeslaDevice>();
            device->setId(settings.value("id").toString());
            device->setUuid(settings.value("uuid").toString());
            device->setName(settings.value("name").toString());
            device->setPlatform(settings.value("platform").toString());
            device->setLauncherVersion(settings.value("launcherVersion").toString());
            device->setStatus(TeslaDevice::statusFromString(settings.value("status").toString()));
            device->setLastSync(settings.value("lastSync").toDateTime());
            device->setLastActive(settings.value("lastActive").toDateTime());
            device->setPushToken(settings.value("pushToken").toString());
            device->setCreatedAt(settings.value("createdAt").toDateTime());
            device->setUpdatedAt(settings.value("updatedAt").toDateTime());
            m_currentAccount->addDevice(device);
        }
        settings.endArray();
    }

    settings.endGroup();
}

void TeslaAuthManager::saveCredentials()
{
    if (!m_currentAccount) {
        return;
    }

    QSettings settings;
    settings.beginGroup("TeslaAuth");

    settings.setValue("email", m_currentAccount->email());
    settings.setValue("accountId", m_currentAccount->id());
    settings.setValue("accountUuid", m_currentAccount->uuid());
    settings.setValue("authProvider", m_currentAccount->authProvider());
    settings.setValue("msaUuid", m_currentAccount->msaUuid());
    settings.setValue("playerName", m_currentAccount->playerName());
    settings.setValue("emailVerified", m_currentAccount->emailVerified());
    settings.setValue("refreshToken", m_currentAccount->refreshToken());
    settings.setValue("accessToken", m_currentAccount->accessToken());
    settings.setValue("accessTokenExpiresAt", m_currentAccount->accessTokenExpiresAt());
    settings.setValue("deviceId", m_deviceId);

    // Save devices
    settings.beginWriteArray("devices");
    auto devices = m_currentAccount->devices();
    for (int i = 0; i < devices.size(); ++i) {
        settings.setArrayIndex(i);
        auto device = devices[i];
        settings.setValue("id", device->id());
        settings.setValue("uuid", device->uuid());
        settings.setValue("name", device->name());
        settings.setValue("platform", device->platform());
        settings.setValue("launcherVersion", device->launcherVersion());
        settings.setValue("status", TeslaDevice::statusToString(device->status()));
        settings.setValue("lastSync", device->lastSync());
        settings.setValue("lastActive", device->lastActive());
        settings.setValue("pushToken", device->pushToken());
        settings.setValue("createdAt", device->createdAt());
        settings.setValue("updatedAt", device->updatedAt());
    }
    settings.endArray();

    settings.endGroup();
    settings.sync();
}

void TeslaAuthManager::clearStoredCredentials()
{
    QSettings settings;
    settings.beginGroup("TeslaAuth");
    settings.remove("");
    settings.endGroup();
    settings.sync();
}

QString TeslaAuthManager::generateDeviceId() const
{
    // Generate a unique device ID based on hardware info
    QString hardwareId = QSysInfo::machineUniqueId();
    if (hardwareId.isEmpty()) {
        hardwareId = QCryptographicHash::hash(QSysInfo::machineHostName().toUtf8() + QCoreApplication::applicationVersion().toUtf8(),
                                              QCryptographicHash::Sha256)
                         .toHex()
                         .left(32);
    }
    return QString("tsl_dev_%1").arg(hardwareId.left(16));
}

QString TeslaAuthManager::getStoredDeviceId() const
{
    QSettings settings;
    settings.beginGroup("TeslaAuth");
    QString id = settings.value("deviceId").toString();
    settings.endGroup();
    return id;
}

void TeslaAuthManager::storeDeviceId(const QString& deviceId)
{
    QSettings settings;
    settings.beginGroup("TeslaAuth");
    settings.setValue("deviceId", deviceId);
    settings.endGroup();
    settings.sync();
}