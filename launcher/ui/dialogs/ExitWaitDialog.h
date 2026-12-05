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

#include <QDialog>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>

namespace TeslaSync {

//! "Exit and wait" dialog: shown while pending uploads/snapshots drain
//! before the application terminates. Reports pending counts, transferred
//! bytes and the current operation; allows the user to cancel the exit.
class ExitWaitDialog : public QDialog {
    Q_OBJECT
   public:
    explicit ExitWaitDialog(QWidget* parent = nullptr);

    void setOperation(const QString& operation);
    void setPending(int pendingUploads, int pendingDownloads, int pendingSnapshots);
    void setBytes(qint64 totalBytes, qint64 completedBytes);
    void setStatus(const QString& status);

   signals:
    void cancelRequested();

   private:
    QLabel* m_operationLabel = nullptr;
    QLabel* m_pendingLabel = nullptr;
    QLabel* m_bytesLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QProgressBar* m_progressBar = nullptr;
    QPushButton* m_cancelButton = nullptr;
};

}  // namespace TeslaSync
