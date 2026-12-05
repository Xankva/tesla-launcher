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

#include <QObject>
#include <QString>
#include <QFileInfo>
#include <QDir>

namespace TeslaPlatform {

enum class Platform {
    Linux,
    Windows,
    macOS,
    FreeBSD,
    OpenBSD,
    Unknown
};

enum class FilesystemCaseSensitivity {
    CaseSensitive,
    CaseInsensitive,
    Mixed
};

struct PlatformInfo {
    Platform platform = Platform::Unknown;
    QString platformName;
    QString kernelVersion;
    QString cpuArchitecture;
    bool is64Bit = true;
    FilesystemCaseSensitivity fsCaseSensitivity = FilesystemCaseSensitivity::CaseSensitive;
    bool supportsSymlinks = true;
    bool supportsHardlinks = true;
    qint64 maxPathLength = 4096;
    QString pathSeparator = "/";
    QStringList reservedNames;
};

// Get current platform info
PlatformInfo getPlatformInfo();

// Path handling
QString normalizePath(const QString& path);
QString toNativePath(const QString& path);
QString fromNativePath(const QString& path);
bool isAbsolutePath(const QString& path);
QString getRelativePath(const QString& from, const QString& to);

// Case sensitivity handling
bool pathsEqual(const QString& path1, const QString& path2);
QString resolveCaseConflict(const QString& path, const QStringList& existingPaths);
bool checkCaseCollision(const QString& path, const QStringList& existingPaths);

// Symlink handling
bool isSymlink(const QString& path);
QString readSymlink(const QString& path);
bool createSymlink(const QString& target, const QString& linkPath);
bool isSymlinkSafe(const QString& linkPath, const QString& rootPath);

// File permissions
QString getNormalizedPermissions(const QFileInfo& info);
bool setNormalizedPermissions(const QString& path, const QString& permissions);

// Long path support (Windows)
QString enableLongPathSupport(const QString& path);
bool isLongPath(const QString& path);

// Platform-specific directories
QString getConfigDirectory();
QString getDataDirectory();
QString getCacheDirectory();
QString getTempDirectory();

// Process execution
bool executeDetached(const QString& program, const QStringList& arguments, QString* errorMessage = nullptr);
bool executeSynchronous(const QString& program, const QStringList& arguments, QString* output = nullptr, QString* errorMessage = nullptr, int timeoutMs = 30000);

// Network
bool isNetworkAvailable();
QString getLocalHostname();

// System info
qint64 getTotalMemory();
qint64 getAvailableMemory();
QString getCPUInfo();
int getCPUCoreCount();

// Time
qint64 getCurrentTimeMs();
QDateTime getBootTime();

}  // namespace TeslaPlatform