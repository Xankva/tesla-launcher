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

#include "ExitWaitDialog.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QProgressBar>

namespace TeslaSync {

ExitWaitDialog::ExitWaitDialog(QWidget* parent) : QDialog(parent)
{
    setWindowTitle(tr("Exiting TeslaLauncher"));
    setModal(true);
    setFixedSize(420, 200);

    auto* layout = new QVBoxLayout(this);

    m_operationLabel = new QLabel(tr("Finishing cloud synchronization…"), this);
    layout->addWidget(m_operationLabel);

    m_pendingLabel = new QLabel(this);
    layout->addWidget(m_pendingLabel);

    m_bytesLabel = new QLabel(this);
    layout->addWidget(m_bytesLabel);

    m_progressBar = new QProgressBar(this);
    m_progressBar->setRange(0, 100);
    layout->addWidget(m_progressBar);

    m_statusLabel = new QLabel(this);
    layout->addWidget(m_statusLabel);

    auto* buttonRow = new QHBoxLayout();
    buttonRow->addStretch();
    m_cancelButton = new QPushButton(tr("Cancel exit"), this);
    connect(m_cancelButton, &QPushButton::clicked, this, [this]() { emit cancelRequested(); });
    buttonRow->addWidget(m_cancelButton);
    layout->addLayout(buttonRow);
}

void ExitWaitDialog::setOperation(const QString& operation)
{
    m_operationLabel->setText(operation);
}

void ExitWaitDialog::setPending(int pendingUploads, int pendingDownloads, int pendingSnapshots)
{
    QStringList parts;
    if (pendingUploads > 0) {
        parts << tr("%n file(s) to upload", "", pendingUploads);
    }
    if (pendingDownloads > 0) {
        parts << tr("%n file(s) to download", "", pendingDownloads);
    }
    if (pendingSnapshots > 0) {
        parts << tr("%n snapshot(s) to commit", "", pendingSnapshots);
    }
    m_pendingLabel->setText(parts.isEmpty() ? tr("Nothing pending") : parts.join(tr(", ")));
}

void ExitWaitDialog::setBytes(qint64 totalBytes, qint64 completedBytes)
{
    if (totalBytes <= 0) {
        m_progressBar->setRange(0, 1);
        m_progressBar->setValue(1);
        m_bytesLabel->setText(tr("All data transferred"));
        return;
    }
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(static_cast<int>((completedBytes * 100) / totalBytes));
    auto fmt = [](qint64 bytes) {
        if (bytes >= 1024 * 1024 * 1024) {
            return QString::number(bytes / (1024.0 * 1024 * 1024), 'f', 1) + " GiB";
        }
        if (bytes >= 1024 * 1024) {
            return QString::number(bytes / (1024.0 * 1024), 'f', 1) + " MiB";
        }
        if (bytes >= 1024) {
            return QString::number(bytes / 1024.0, 'f', 1) + " KiB";
        }
        return QString::number(bytes) + " B";
    };
    m_bytesLabel->setText(tr("%1 of %2 transferred").arg(fmt(completedBytes), fmt(totalBytes)));
}

void ExitWaitDialog::setStatus(const QString& status)
{
    m_statusLabel->setText(status);
}

}  // namespace TeslaSync
