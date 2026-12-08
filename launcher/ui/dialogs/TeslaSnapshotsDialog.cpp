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

#include "TeslaSnapshotsDialog.h"

#include <QApplication>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include "Application.h"
#include "minecraft/MinecraftInstance.h"
#include "tesla/TeslaSyncEngine.h"

namespace {
QString formatBytes(qint64 bytes)
{
    if (bytes < 1024) {
        return QStringLiteral("%1 B").arg(bytes);
    }
    if (bytes < 1024 * 1024) {
        return QStringLiteral("%1 KiB").arg(bytes / 1024.0, 0, 'f', 1);
    }
    if (bytes < 1024LL * 1024 * 1024) {
        return QStringLiteral("%1 MiB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
    }
    return QStringLiteral("%1 GiB").arg(bytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}
}  // namespace

TeslaSnapshotsDialog::TeslaSnapshotsDialog(MinecraftInstance* instance, QWidget* parent) : QDialog(parent), m_instance(instance)
{
    setWindowTitle(tr("Cloud Snapshots"));
    resize(720, 420);

    auto* layout = new QVBoxLayout(this);

    auto* hint = new QLabel(tr("Immutable revisions stored in Tesla Cloud for this instance. Restoring "
                               "downloads and verifies the snapshot, then publishes it as a new revision "
                               "(history is never rewritten). Files not in the snapshot are moved to a "
                               "backup folder, never deleted."),
                            this);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(6);
    m_table->setHorizontalHeaderLabels({ tr("Revision"), tr("Created"), tr("Files"), tr("Size"), tr("Parent"), tr("Description") });
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(m_table, 1);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);
    layout->addWidget(m_statusLabel);

    auto* buttons = new QHBoxLayout();
    auto* refreshButton = new QPushButton(tr("Refresh"), this);
    m_restoreButton = new QPushButton(tr("Restore Selected"), this);
    m_deleteButton = new QPushButton(tr("Delete Selected"), this);
    auto* closeButton = new QPushButton(tr("Close"), this);
    buttons->addWidget(refreshButton);
    buttons->addWidget(m_restoreButton);
    buttons->addWidget(m_deleteButton);
    buttons->addStretch();
    buttons->addWidget(closeButton);
    layout->addLayout(buttons);

    connect(refreshButton, &QPushButton::clicked, this, &TeslaSnapshotsDialog::refresh);
    connect(m_restoreButton, &QPushButton::clicked, this, &TeslaSnapshotsDialog::restoreSelected);
    connect(m_deleteButton, &QPushButton::clicked, this, &TeslaSnapshotsDialog::deleteSelected);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, [this] {
        const bool hasSelection = m_table->currentRow() >= 0;
        m_restoreButton->setEnabled(hasSelection);
        m_deleteButton->setEnabled(hasSelection);
    });

    refresh();
}

void TeslaSnapshotsDialog::refresh()
{
    m_table->setRowCount(0);
    m_restoreButton->setEnabled(false);
    m_deleteButton->setEnabled(false);

    auto* engine = APPLICATION->syncEngine();
    if (!engine || !m_instance) {
        m_statusLabel->setText(tr("Cloud sync engine is not available."));
        return;
    }

    QApplication::setOverrideCursor(Qt::WaitCursor);
    const auto snapshots = engine->listSnapshots(engine->cloudInstanceIdFor(m_instance));
    QApplication::restoreOverrideCursor();

    if (snapshots.isEmpty()) {
        m_statusLabel->setText(tr("No snapshots found (or the cloud is unreachable)."));
        return;
    }

    m_table->setRowCount(snapshots.size());
    for (int row = 0; row < snapshots.size(); ++row) {
        const auto& snapshot = snapshots[row];
        auto* revisionItem = new QTableWidgetItem(QString::number(snapshot.revision));
        revisionItem->setData(Qt::UserRole, snapshot.revision);
        m_table->setItem(row, 0, revisionItem);
        m_table->setItem(row, 1, new QTableWidgetItem(snapshot.createdAt.toLocalTime().toString("yyyy-MM-dd HH:mm")));
        m_table->setItem(row, 2, new QTableWidgetItem(QString::number(snapshot.fileCount)));
        m_table->setItem(row, 3, new QTableWidgetItem(formatBytes(snapshot.totalBytes)));
        m_table->setItem(
            row, 4, new QTableWidgetItem(snapshot.parentRevision > 0 ? QString::number(snapshot.parentRevision) : QStringLiteral("—")));
        m_table->setItem(row, 5, new QTableWidgetItem(snapshot.description));
    }
    m_statusLabel->setText(tr("%1 snapshot(s).").arg(snapshots.size()));
}

int TeslaSnapshotsDialog::selectedRevision() const
{
    const int row = m_table->currentRow();
    if (row < 0) {
        return 0;
    }
    auto* item = m_table->item(row, 0);
    return item ? item->data(Qt::UserRole).toInt() : 0;
}

void TeslaSnapshotsDialog::restoreSelected()
{
    const int revision = selectedRevision();
    auto* engine = APPLICATION->syncEngine();
    if (revision <= 0 || !engine || !m_instance) {
        return;
    }
    const auto answer =
        QMessageBox::question(this, tr("Restore snapshot"),
                              tr("Restore revision %1 over this instance?\n\nEvery file is downloaded and verified, local files "
                                 "that are not part of the snapshot are moved to a backup folder, and the result is published as a "
                                 "new cloud revision.")
                                  .arg(revision));
    if (answer != QMessageBox::Yes) {
        return;
    }

    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool ok = engine->restoreSnapshot(m_instance, revision);
    QApplication::restoreOverrideCursor();

    if (ok) {
        QMessageBox::information(this, tr("Restore snapshot"), tr("Revision %1 restored and published.").arg(revision));
        refresh();
    } else {
        QMessageBox::warning(this, tr("Restore snapshot"),
                             tr("Revision %1 could not be restored. See the launcher log for details.").arg(revision));
    }
}

void TeslaSnapshotsDialog::deleteSelected()
{
    const int revision = selectedRevision();
    auto* engine = APPLICATION->syncEngine();
    if (revision <= 0 || !engine || !m_instance) {
        return;
    }
    const auto answer =
        QMessageBox::question(this, tr("Delete snapshot"),
                              tr("Delete revision %1 from the cloud?\n\nThe latest revision is never deleted. If another revision "
                                 "was derived from this one, its lineage is re-linked; its contents are unaffected because every "
                                 "snapshot is complete.")
                                  .arg(revision));
    if (answer != QMessageBox::Yes) {
        return;
    }

    QApplication::setOverrideCursor(Qt::WaitCursor);
    // The user explicitly confirmed the prune; the backend still refuses the
    // latest revision.
    const bool ok = engine->deleteSnapshot(engine->cloudInstanceIdFor(m_instance), revision, true);
    QApplication::restoreOverrideCursor();

    if (ok) {
        refresh();
    } else {
        QMessageBox::warning(this, tr("Delete snapshot"),
                             tr("Revision %1 could not be deleted (it may be the latest revision or still "
                                "referenced by a newer one).")
                                 .arg(revision));
    }
}
