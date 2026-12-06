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

#include "TeslaPlatform.h"
#include <QSysInfo>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QProcess>
#include <QNetworkInterface>
#include <QDateTime>
#include <QtGlobal>

#if defined(Q_OS_WIN)
#include <windows.h>
#include <shlobj.h>
#include <versionhelpers.h>
#elif defined(Q_OS_LINUX)
#include <sys/utsname.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <fstream>
#elif defined(Q_OS_MACOS)
#include <sys/utsname.h>
#include <sys/sysctl.h>
#include <mach/mach.h>
#include <mach/mach_host.h>
#endif

namespace TeslaPlatform {

PlatformInfo getPlatformInfo()
{
    PlatformInfo info;

    // Detect platform
#if defined(Q_OS_WIN)
    info.platform = Platform::Windows;
    info.platformName = "Windows";
    info.pathSeparator = "\\";
    info.maxPathLength = 32767;  // With long path support
    info.fsCaseSensitivity = FilesystemCaseSensitivity::CaseInsensitive;
    info.reservedNames = {"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4",
                          "COM5", "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2",
                          "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
#elif defined(Q_OS_MACOS)
    info.platform = Platform::macOS;
    info.platformName = "macOS";
    info.pathSeparator = "/";
    info.maxPathLength = 1024;
    info.fsCaseSensitivity = FilesystemCaseSensitivity::Mixed;  // APFS can be case-sensitive
#elif defined(Q_OS_LINUX)
    info.platform = Platform::Linux;
    info.platformName = "Linux";
    info.pathSeparator = "/";
    info.maxPathLength = 4096;
    info.fsCaseSensitivity = FilesystemCaseSensitivity::CaseSensitive;
#elif defined(Q_OS_FREEBSD)
    info.platform = Platform::FreeBSD;
    info.platformName = "FreeBSD";
    info.pathSeparator = "/";
    info.maxPathLength = 1024;
    info.fsCaseSensitivity = FilesystemCaseSensitivity::CaseSensitive;
#elif defined(Q_OS_OPENBSD)
    info.platform = Platform::OpenBSD;
    info.platformName = "OpenBSD";
    info.pathSeparator = "/";
    info.maxPathLength = 1024;
    info.fsCaseSensitivity = FilesystemCaseSensitivity::CaseSensitive;
#else
    info.platform = Platform::Unknown;
    info.platformName = "Unknown";
    info.pathSeparator = "/";
    info.maxPathLength = 4096;
    info.fsCaseSensitivity = FilesystemCaseSensitivity::CaseSensitive;
#endif

    // Kernel version
    info.kernelVersion = QSysInfo::kernelVersion();

    // CPU architecture
    info.cpuArchitecture = QSysInfo::currentCpuArchitecture();
    info.is64Bit = (QSysInfo::WordSize == 64);

    // Symlink support
#if defined(Q_OS_WIN)
    info.supportsSymlinks = true;  // Requires admin or developer mode
    info.supportsHardlinks = true;
#else
    info.supportsSymlinks = true;
    info.supportsHardlinks = true;
#endif

    return info;
}

QString normalizePath(const QString& path)
{
    if (path.isEmpty()) return path;

    QString result = path;

    // Normalize separators
    PlatformInfo info = getPlatformInfo();
    if (info.pathSeparator == "\\") {
        result.replace('/', '\\');
    } else {
        result.replace('\\', '/');
    }

    // Remove duplicate separators
    QString separator = info.pathSeparator;
    QString doubleSep = separator + separator;
    while (result.contains(doubleSep)) {
        result.replace(doubleSep, separator);
    }

    // Remove trailing separator (except for root)
    if (result.length() > 1 && result.endsWith(separator)) {
        result.chop(1);
    }

    return result;
}

QString toNativePath(const QString& path)
{
    return QDir::toNativeSeparators(path);
}

QString fromNativePath(const QString& path)
{
    return QDir::fromNativeSeparators(path);
}

bool isAbsolutePath(const QString& path)
{
    return QDir::isAbsolutePath(path);
}

QString getRelativePath(const QString& from, const QString& to)
{
    QDir fromDir(from);
    return fromDir.relativeFilePath(to);
}

bool pathsEqual(const QString& path1, const QString& path2)
{
    PlatformInfo info = getPlatformInfo();

    QString norm1 = normalizePath(path1);
    QString norm2 = normalizePath(path2);

    if (info.fsCaseSensitivity == FilesystemCaseSensitivity::CaseInsensitive) {
        return norm1.toLower() == norm2.toLower();
    }

    return norm1 == norm2;
}

QString resolveCaseConflict(const QString& path, const QStringList& existingPaths)
{
    PlatformInfo info = getPlatformInfo();
    if (info.fsCaseSensitivity != FilesystemCaseSensitivity::CaseInsensitive) {
        return path;  // No conflict on case-sensitive FS
    }

    QString lowerPath = path.toLower();
    for (const QString& existing : existingPaths) {
        if (existing.toLower() == lowerPath && existing != path) {
            // Conflict found - return existing path to maintain consistency
            return existing;
        }
    }
    return path;
}

bool checkCaseCollision(const QString& path, const QStringList& existingPaths)
{
    PlatformInfo info = getPlatformInfo();
    if (info.fsCaseSensitivity != FilesystemCaseSensitivity::CaseInsensitive) {
        return false;
    }

    QString lowerPath = path.toLower();
    for (const QString& existing : existingPaths) {
        if (existing.toLower() == lowerPath && existing != path) {
            return true;
        }
    }
    return false;
}

bool isSymlink(const QString& path)
{
    QFileInfo info(path);
    return info.isSymLink();
}

QString readSymlink(const QString& path)
{
    QFileInfo info(path);
    if (info.isSymLink()) {
        return info.symLinkTarget();
    }
    return QString();
}

bool createSymlink(const QString& target, const QString& linkPath)
{
#if defined(Q_OS_WIN)
    // Windows requires special handling for symlinks
    QFileInfo targetInfo(target);
    DWORD flags = targetInfo.isDir() ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0;
    return CreateSymbolicLinkW(
        reinterpret_cast<LPCWSTR>(linkPath.utf16()),
        reinterpret_cast<LPCWSTR>(target.utf16()),
        flags) != 0;
#else
    return QFile::link(target, linkPath);
#endif
}

bool isSymlinkSafe(const QString& linkPath, const QString& rootPath)
{
    QString target = readSymlink(linkPath);
    if (target.isEmpty()) return false;

    QFileInfo linkInfo(linkPath);
    QString linkDir = linkInfo.absolutePath();
    QString resolvedTarget = QDir(linkDir).absoluteFilePath(target);
    QFileInfo targetInfo(resolvedTarget);

    QString canonicalRoot = QDir(rootPath).canonicalPath();
    QString canonicalTarget = targetInfo.canonicalPath();

    return canonicalTarget.startsWith(canonicalRoot);
}

QString getNormalizedPermissions(const QFileInfo& info)
{
    QFile::Permissions perms = info.permissions();
    QString permStr;
    permStr += (perms & QFile::ReadOwner) ? 'r' : '-';
    permStr += (perms & QFile::WriteOwner) ? 'w' : '-';
    permStr += (perms & QFile::ExeOwner) ? 'x' : '-';
    permStr += (perms & QFile::ReadGroup) ? 'r' : '-';
    permStr += (perms & QFile::WriteGroup) ? 'w' : '-';
    permStr += (perms & QFile::ExeGroup) ? 'x' : '-';
    permStr += (perms & QFile::ReadOther) ? 'r' : '-';
    permStr += (perms & QFile::WriteOther) ? 'w' : '-';
    permStr += (perms & QFile::ExeOther) ? 'x' : '-';
    return permStr;
}

bool setNormalizedPermissions(const QString& path, const QString& permissions)
{
    if (permissions.length() != 9) return false;

    QFile::Permissions perms = QFile::Permissions(0);

    if (permissions[0] == 'r') perms |= QFile::ReadOwner;
    if (permissions[1] == 'w') perms |= QFile::WriteOwner;
    if (permissions[2] == 'x') perms |= QFile::ExeOwner;
    if (permissions[3] == 'r') perms |= QFile::ReadGroup;
    if (permissions[4] == 'w') perms |= QFile::WriteGroup;
    if (permissions[5] == 'x') perms |= QFile::ExeGroup;
    if (permissions[6] == 'r') perms |= QFile::ReadOther;
    if (permissions[7] == 'w') perms |= QFile::WriteOther;
    if (permissions[8] == 'x') perms |= QFile::ExeOther;

    return QFile::setPermissions(path, perms);
}

QString enableLongPathSupport(const QString& path)
{
#if defined(Q_OS_WIN)
    QString result = path;
    if (!path.startsWith("\\\\?\\") && path.length() > 260) {
        result = "\\\\?\\" + QDir::toNativeSeparators(path);
    }
    return result;
#else
    return path;
#endif
}

bool isLongPath(const QString& path)
{
#if defined(Q_OS_WIN)
    return path.length() > 260;
#else
    return false;
#endif
}

QString getConfigDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
}

QString getDataDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
}

QString getCacheDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
}

QString getTempDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::TempLocation);
}

bool executeDetached(const QString& program, const QStringList& arguments, QString* errorMessage)
{
    QProcess process;
    process.setProgram(program);
    process.setArguments(arguments);
    process.setProcessChannelMode(QProcess::ForwardedChannels);

    if (!process.startDetached()) {
        if (errorMessage) {
            *errorMessage = QObject::tr("Failed to start process: %1").arg(process.errorString());
        }
        return false;
    }
    return true;
}

bool executeSynchronous(const QString& program, const QStringList& arguments, QString* output, QString* errorMessage, int timeoutMs)
{
    QProcess process;
    process.setProgram(program);
    process.setArguments(arguments);
    process.start();

    if (!process.waitForStarted(5000)) {
        if (errorMessage) {
            *errorMessage = QObject::tr("Process failed to start: %1").arg(process.errorString());
        }
        return false;
    }

    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        process.waitForFinished(1000);
        if (errorMessage) {
            *errorMessage = QObject::tr("Process timed out after %1 ms").arg(timeoutMs);
        }
        return false;
    }

    if (output) {
        *output = QString::fromUtf8(process.readAllStandardOutput());
    }

    if (process.exitCode() != 0) {
        if (errorMessage) {
            *errorMessage = QString::fromUtf8(process.readAllStandardError());
        }
        return false;
    }

    return true;
}

bool isNetworkAvailable()
{
    const QList<QNetworkInterface> interfaces = QNetworkInterface::allInterfaces();
    // NOTE: do not name this variable "interface" - Windows headers define
    // `interface` as a macro (struct), which breaks the MSVC build.
    for (const QNetworkInterface& networkInterface : interfaces) {
        if (networkInterface.flags() & QNetworkInterface::IsUp &&
            networkInterface.flags() & QNetworkInterface::IsRunning &&
            !(networkInterface.flags() & QNetworkInterface::IsLoopBack)) {
            return true;
        }
    }
    return false;
}

QString getLocalHostname()
{
    return QSysInfo::machineHostName();
}

qint64 getTotalMemory()
{
#if defined(Q_OS_LINUX)
    std::ifstream meminfo("/proc/meminfo");
    std::string line;
    while (std::getline(meminfo, line)) {
        if (line.rfind("MemTotal:", 0) == 0) {
            size_t pos = line.find("kB");
            if (pos != std::string::npos) {
                std::string value = line.substr(9, pos - 9);
                return std::stoll(value) * 1024;  // Convert kB to bytes
            }
        }
    }
#elif defined(Q_OS_MACOS)
    int mib[2] = {CTL_HW, HW_MEMSIZE};
    int64_t memSize = 0;
    size_t len = sizeof(memSize);
    if (sysctl(mib, 2, &memSize, &len, nullptr, 0) == 0) {
        return memSize;
    }
#elif defined(Q_OS_WIN)
    MEMORYSTATUSEX status;
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status)) {
        return status.ullTotalPhys;
    }
#endif
    return 0;
}

qint64 getAvailableMemory()
{
#if defined(Q_OS_LINUX)
    std::ifstream meminfo("/proc/meminfo");
    std::string line;
    qint64 available = 0;
    while (std::getline(meminfo, line)) {
        if (line.rfind("MemAvailable:", 0) == 0) {
            size_t pos = line.find("kB");
            if (pos != std::string::npos) {
                std::string value = line.substr(13, pos - 13);
                available = std::stoll(value) * 1024;
                break;
            }
        }
    }
    return available;
#elif defined(Q_OS_MACOS)
    // Use host_statistics
    mach_port_t host_port = mach_host_self();
    mach_msg_type_number_t count = HOST_VM_INFO_COUNT;
    vm_statistics_data_t vm_stat;
    if (host_statistics(host_port, HOST_VM_INFO, (host_info_t)&vm_stat, &count) == KERN_SUCCESS) {
        vm_size_t page_size;
        host_page_size(host_port, &page_size);
        return (vm_stat.free_count + vm_stat.inactive_count) * page_size;
    }
#elif defined(Q_OS_WIN)
    MEMORYSTATUSEX status;
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status)) {
        return status.ullAvailPhys;
    }
#endif
    return 0;
}

QString getCPUInfo()
{
#if defined(Q_OS_LINUX)
    std::ifstream cpuinfo("/proc/cpuinfo");
    std::string line;
    while (std::getline(cpuinfo, line)) {
        if (line.rfind("model name", 0) == 0) {
            size_t pos = line.find(':');
            if (pos != std::string::npos) {
                return QString::fromStdString(line.substr(pos + 2)).trimmed();
            }
        }
    }
#elif defined(Q_OS_MACOS)
    size_t len = 0;
    sysctlbyname("machdep.cpu.brand_string", nullptr, &len, nullptr, 0);
    char* buffer = new char[len];
    if (sysctlbyname("machdep.cpu.brand_string", buffer, &len, nullptr, 0) == 0) {
        QString result = QString::fromUtf8(buffer).trimmed();
        delete[] buffer;
        return result;
    }
    delete[] buffer;
#elif defined(Q_OS_WIN)
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        wchar_t buffer[256];
        DWORD size = sizeof(buffer);
        if (RegQueryValueExW(hKey, L"ProcessorNameString", nullptr, nullptr, (LPBYTE)buffer, &size) == ERROR_SUCCESS) {
            QString result = QString::fromWCharArray(buffer).trimmed();
            RegCloseKey(hKey);
            return result;
        }
        RegCloseKey(hKey);
    }
#endif
    return QSysInfo::currentCpuArchitecture();
}

int getCPUCoreCount()
{
    return QThread::idealThreadCount();
}

qint64 getCurrentTimeMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

QDateTime getBootTime()
{
#if defined(Q_OS_LINUX)
    std::ifstream stat("/proc/stat");
    std::string line;
    while (std::getline(stat, line)) {
        if (line.rfind("btime ", 0) == 0) {
            time_t bootTime = std::stoll(line.substr(6));
            return QDateTime::fromSecsSinceEpoch(bootTime);
        }
    }
#elif defined(Q_OS_MACOS)
    time_t bootTime;
    size_t len = sizeof(bootTime);
    int mib[2] = {CTL_KERN, KERN_BOOTTIME};
    struct timeval tv;
    if (sysctl(mib, 2, &tv, &len, nullptr, 0) == 0) {
        return QDateTime::fromSecsSinceEpoch(tv.tv_sec);
    }
#elif defined(Q_OS_WIN)
    // Use GetTickCount64 to calculate boot time
    ULONGLONG tickCount = GetTickCount64();
    return QDateTime::currentDateTimeUtc().addMSecs(-static_cast<qint64>(tickCount));
#endif
    return QDateTime();
}

}  // namespace TeslaPlatform