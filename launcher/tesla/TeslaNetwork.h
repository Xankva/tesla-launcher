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

#include <QIODevice>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace TeslaSync {

//! Inactivity timeout applied to every cloud request.
//!
//! Without it a request to an unreachable/stalled backend can stay pending
//! forever. Sync workers wait on those replies in nested event loops, so a
//! stalled request also blocks application shutdown (Qt waits for the global
//! thread pool), which is what made the tray Exit action appear to hang.
constexpr int kTransferTimeoutMs = 30000;

/**
 * QNetworkAccessManager that always applies a transfer (inactivity) timeout.
 *
 * Requests that explicitly set their own timeout are left untouched.
 */
class TimeoutNetworkAccessManager : public QNetworkAccessManager
{
public:
    using QNetworkAccessManager::QNetworkAccessManager;

protected:
    QNetworkReply* createRequest(Operation op, const QNetworkRequest& request, QIODevice* outgoingData) override
    {
        QNetworkRequest req(request);
        if (req.transferTimeout() == 0) {
            req.setTransferTimeout(kTransferTimeoutMs);
        }
        return QNetworkAccessManager::createRequest(op, req, outgoingData);
    }
};

}  // namespace TeslaSync
