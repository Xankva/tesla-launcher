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
#include "../../tesla/TeslaSyncEngine.h"

class QProgressBar;
class QLabel;
class QPushButton;
class QVBoxLayout;
class QHBoxLayout;
class QTableWidget;

class TeslaSyncProgressDialog : public QDialog
{
    Q_OBJECT
public:
    explicit TeslaSyncProgressDialog(const QString& syncId, const QString& instanceName, QWidget* parent = nullptr);
    virtual ~TeslaSyncProgressDialog() override;

    void updateProgress(const TeslaSync::SyncProgress& progress);
    void setPaused(bool paused);
    void setCompleted(bool success, const QString& errorMessage = QString());

signals:
    void pauseRequested();
    void resumeRequested();
    void cancelRequested();

private slots:
    void onPauseClicked();
    void onCancelClicked();

private:
    void setupUI();

    QString m_syncId;
    bool m_isPaused = false;
    bool m_isCompleted = false;

    QLabel* m_instanceLabel = nullptr;
    QProgressBar* m_overallProgressBar = nullptr;
    QLabel* m_progressLabel = nullptr;
    QLabel* m_speedLabel = nullptr;
    QLabel* m_etaLabel = nullptr;
    QLabel* m_currentFileLabel = nullptr;
    QLabel* m_statusLabel = nullptr;

    QPushButton* m_pauseButton = nullptr;
    QPushButton* m_cancelButton = nullptr;
    QPushButton* m_closeButton = nullptr;
};