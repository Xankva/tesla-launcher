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

#include "TeslaSyncProgressDialog.h"
#include "../../tesla/TeslaSyncEngine.h"
#include "../../tesla/TeslaUtils.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QDateTime>
#include <QTimer>

TeslaSyncProgressDialog::TeslaSyncProgressDialog(const QString& syncId, const QString& instanceName, QWidget* parent)
    : QDialog(parent), m_syncId(syncId)
{
    setWindowTitle(tr("Synchronizing: %1").arg(instanceName));
    setMinimumSize(500, 300);
    setModal(true);
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);

    setupUI();
}

TeslaSyncProgressDialog::~TeslaSyncProgressDialog() = default;

void TeslaSyncProgressDialog::setupUI()
{
    auto layout = new QVBoxLayout(this);
    layout->setSpacing(12);

    // Instance name
    m_instanceLabel = new QLabel(tr("Instance: %1").arg(windowTitle().replace("Synchronizing: ", "")));
    m_instanceLabel->setStyleSheet("font-weight: bold; font-size: 14px;");
    layout->addWidget(m_instanceLabel);

    // Overall progress bar
    m_overallProgressBar = new QProgressBar();
    m_overallProgressBar->setMinimum(0);
    m_overallProgressBar->setMaximum(100);
    m_overallProgressBar->setTextVisible(true);
    m_overallProgressBar->setFormat(tr("%p% - %v of %m files"));
    layout->addWidget(m_overallProgressBar);

    // Progress details
    auto detailsLayout = new QHBoxLayout();

    m_progressLabel = new QLabel(tr("0 / 0 files"));
    detailsLayout->addWidget(m_progressLabel);

    detailsLayout->addStretch();

    m_speedLabel = new QLabel(tr("Up: 0 B/s  Down: 0 B/s"));
    detailsLayout->addWidget(m_speedLabel);

    detailsLayout->addStretch();

    m_etaLabel = new QLabel(tr("ETA: Calculating..."));
    detailsLayout->addWidget(m_etaLabel);

    layout->addLayout(detailsLayout);

    // Current file
    m_currentFileLabel = new QLabel(tr("Current: Waiting..."));
    m_currentFileLabel->setWordWrap(true);
    m_currentFileLabel->setStyleSheet("color: gray; font-size: 11px;");
    layout->addWidget(m_currentFileLabel);

    // Status
    m_statusLabel = new QLabel(tr("Preparing..."));
    m_statusLabel->setStyleSheet("font-weight: bold;");
    layout->addWidget(m_statusLabel);

    // Buttons
    auto buttonLayout = new QHBoxLayout();
    buttonLayout->addStretch();

    m_pauseButton = new QPushButton(tr("Pause"));
    connect(m_pauseButton, &QPushButton::clicked, this, &TeslaSyncProgressDialog::onPauseClicked);
    buttonLayout->addWidget(m_pauseButton);

    m_cancelButton = new QPushButton(tr("Cancel"));
    connect(m_cancelButton, &QPushButton::clicked, this, &TeslaSyncProgressDialog::onCancelClicked);
    buttonLayout->addWidget(m_cancelButton);

    m_closeButton = new QPushButton(tr("Close"));
    m_closeButton->setVisible(false);
    connect(m_closeButton, &QPushButton::clicked, this, &QDialog::accept);
    buttonLayout->addWidget(m_closeButton);

    layout->addLayout(buttonLayout);
}

void TeslaSyncProgressDialog::updateProgress(const TeslaSync::SyncProgress& progress)
{
    m_overallProgressBar->setMaximum(progress.filesTotal > 0 ? progress.filesTotal : 100);
    m_overallProgressBar->setValue(progress.filesCompleted);

    m_progressLabel->setText(tr("%1 / %2 files").arg(progress.filesCompleted).arg(progress.filesTotal));

    m_speedLabel->setText(tr("Up: %1/s  Down: %2/s")
        .arg(TeslaUtils::formatBytes(progress.uploadSpeed))
        .arg(TeslaUtils::formatBytes(progress.downloadSpeed)));

    m_currentFileLabel->setText(tr("Current: %1").arg(progress.currentFile.isEmpty() ? tr("—") : progress.currentFile));

    // Calculate ETA
    if (progress.filesTotal > 0 && progress.filesCompleted > 0 && progress.filesCompleted < progress.filesTotal) {
        qint64 remainingFiles = progress.filesTotal - progress.filesCompleted;
        qint64 avgSpeed = (progress.uploadSpeed + progress.downloadSpeed) / 2;
        if (avgSpeed > 0) {
            qint64 remainingBytes = progress.bytesTotal - progress.bytesCompleted;
            qint64 etaSeconds = remainingBytes / avgSpeed;
            if (etaSeconds > 3600) {
                m_etaLabel->setText(tr("ETA: %1h %2m").arg(etaSeconds / 3600).arg((etaSeconds % 3600) / 60));
            } else if (etaSeconds > 60) {
                m_etaLabel->setText(tr("ETA: %1m %2s").arg(etaSeconds / 60).arg(etaSeconds % 60));
            } else {
                m_etaLabel->setText(tr("ETA: %1s").arg(etaSeconds));
            }
        } else {
            m_etaLabel->setText(tr("ETA: Calculating..."));
        }
    } else {
        m_etaLabel->setText(tr("ETA: —"));
    }

    // Status text
    QString statusText;
    switch (progress.status) {
        case TeslaSync::SyncStatus::Pending: statusText = tr("Pending..."); break;
        case TeslaSync::SyncStatus::Running: statusText = tr("Synchronizing..."); break;
        case TeslaSync::SyncStatus::Paused: statusText = tr("Paused"); break;
        case TeslaSync::SyncStatus::Completed: statusText = tr("Completed"); break;
        case TeslaSync::SyncStatus::Failed: statusText = tr("Failed: %1").arg(progress.errorMessage); break;
        case TeslaSync::SyncStatus::Cancelled: statusText = tr("Cancelled"); break;
    }
    m_statusLabel->setText(statusText);

    // Update pause button text
    if (progress.status == TeslaSync::SyncStatus::Paused) {
        m_pauseButton->setText(tr("Resume"));
        m_isPaused = true;
    } else {
        m_pauseButton->setText(tr("Pause"));
        m_isPaused = false;
    }
}

void TeslaSyncProgressDialog::setPaused(bool paused)
{
    m_isPaused = paused;
    m_pauseButton->setText(paused ? tr("Resume") : tr("Pause"));
}

void TeslaSyncProgressDialog::setCompleted(bool success, const QString& errorMessage)
{
    m_isCompleted = true;
    m_pauseButton->setVisible(false);
    m_cancelButton->setVisible(false);
    m_closeButton->setVisible(true);

    if (success) {
        m_statusLabel->setText(tr("Synchronization completed successfully!"));
        m_statusLabel->setStyleSheet("color: green; font-weight: bold;");
        m_overallProgressBar->setValue(m_overallProgressBar->maximum());
    } else {
        m_statusLabel->setText(tr("Synchronization failed: %1").arg(errorMessage));
        m_statusLabel->setStyleSheet("color: red; font-weight: bold;");
    }
}

void TeslaSyncProgressDialog::onPauseClicked()
{
    if (m_isPaused) {
        emit resumeRequested();
    } else {
        emit pauseRequested();
    }
}

void TeslaSyncProgressDialog::onCancelClicked()
{
    int ret = QMessageBox::question(this, tr("Cancel Sync"),
        tr("Are you sure you want to cancel the synchronization?\n"
           "Partial progress will be saved and can be resumed later."),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);

    if (ret == QMessageBox::Yes) {
        emit cancelRequested();
        m_cancelButton->setEnabled(false);
        m_statusLabel->setText(tr("Cancelling..."));
    }
}

