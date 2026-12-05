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

#include <QString>
#include <QDateTime>

namespace TeslaUtils {

/**
 * Format bytes into human-readable string (B, KB, MB, GB, TB)
 */
static inline QString formatBytes(qint64 bytes)
{
    static const QStringList units = {"B", "KB", "MB", "GB", "TB"};
    double size = bytes;
    int unit = 0;
    while (size >= 1024.0 && unit < units.size() - 1) {
        size /= 1024.0;
        unit++;
    }
    return QString("%1 %2").arg(size, 0, 'f', 1).arg(units[unit]);
}

/**
 * Format date/time for display
 */
static inline QString formatDateTime(const QDateTime& dt)
{
    if (!dt.isValid()) {
        return QString();
    }
    return dt.toString("yyyy-MM-dd HH:mm");
}

/**
 * Format duration in milliseconds to human-readable string
 */
static inline QString formatDuration(qint64 milliseconds)
{
    if (milliseconds < 0) milliseconds = 0;

    qint64 seconds = milliseconds / 1000;
    qint64 minutes = seconds / 60;
    qint64 hours = minutes / 60;
    qint64 days = hours / 24;

    if (days > 0) {
        return QString("%1d %2h %3m").arg(days).arg(hours % 24).arg(minutes % 60);
    } else if (hours > 0) {
        return QString("%1h %2m %3s").arg(hours).arg(minutes % 60).arg(seconds % 60);
    } else if (minutes > 0) {
        return QString("%1m %2s").arg(minutes).arg(seconds % 60);
    } else {
        return QString("%1s").arg(seconds);
    }
}

} // namespace TeslaUtils