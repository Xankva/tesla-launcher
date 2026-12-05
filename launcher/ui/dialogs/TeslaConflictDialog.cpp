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

#include "TeslaConflictDialog.h"
#include "../../tesla/TeslaConflictResolver.h"
#include "../../tesla/TeslaUtils.h"
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QPushButton>
#include <QLabel>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QComboBox>
#include <QMessageBox>
#include <QFileInfo>

TeslaConflictDialog::TeslaConflictDialog(const QList<TeslaConflictResolver::ConflictSummary>& conflicts, QWidget* parent)
    : QDialog(parent), m_conflicts(conflicts)
{
    setWindowTitle(tr("Sync Conflicts Detected"));
    setMinimumSize(800, 500);
    setModal(true);

    setupUI();
    populateTable();
}

TeslaConflictDialog::~TeslaConflictDialog() = default;

void TeslaConflictDialog::setupUI()
{
    auto layout = new QVBoxLayout(this);

    // Info label
    auto infoLabel = new QLabel(tr(
        "The following files have conflicts between your local version and the cloud version. "
        "Choose how to resolve each conflict:"
    ));
    infoLabel->setWordWrap(true);
    layout->addWidget(infoLabel);

    // Conflict table
    m_table = new QTableWidget();
    m_table->setColumnCount(7);
    m_table->setHorizontalHeaderLabels({
        tr("File"), tr("Local Size"), tr("Cloud Size"),
        tr("Local Modified"), tr("Cloud Modified"),
        tr("Type"), tr("Resolution")
    });
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    layout->addWidget(m_table);

    // Button box
    m_buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(m_buttonBox, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(m_buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(m_buttonBox);
}

void TeslaConflictDialog::populateTable()
{
    m_table->setRowCount(m_conflicts.size());

    for (int i = 0; i < m_conflicts.size(); ++i) {
        const auto& conflict = m_conflicts[i];

        // File name
        m_table->setItem(i, 0, new QTableWidgetItem(conflict.displayName));
        m_table->item(i, 0)->setToolTip(conflict.filePath);

        // Local size
        m_table->setItem(i, 1, new QTableWidgetItem(TeslaUtils::formatBytes(conflict.localSize)));

        // Cloud size
        m_table->setItem(i, 2, new QTableWidgetItem(TeslaUtils::formatBytes(conflict.remoteSize)));

        // Local modified
        m_table->setItem(i, 3, new QTableWidgetItem(
            conflict.localModified.isValid() ? TeslaUtils::formatDateTime(conflict.localModified) : tr("Unknown")));

        // Cloud modified
        m_table->setItem(i, 4, new QTableWidgetItem(
            conflict.remoteModified.isValid() ? TeslaUtils::formatDateTime(conflict.remoteModified) : tr("Unknown")));

        // Type
        QString typeText = conflict.isBinary ? tr("Binary") : tr("Text (mergeable)");
        auto typeItem = new QTableWidgetItem(typeText);
        if (conflict.isBinary) {
            typeItem->setForeground(Qt::red);
        } else {
            typeItem->setForeground(Qt::green);
        }
        m_table->setItem(i, 5, typeItem);

        // Resolution combo
        auto combo = new QComboBox();
        combo->addItem(tr("Keep Local"), QVariant::fromValue(TeslaConflictResolver::ResolutionStrategy::KeepLocal));
        combo->addItem(tr("Keep Cloud"), QVariant::fromValue(TeslaConflictResolver::ResolutionStrategy::KeepRemote));
        combo->addItem(tr("Keep Both"), QVariant::fromValue(TeslaConflictResolver::ResolutionStrategy::KeepBoth));

        if (conflict.canMerge) {
            combo->addItem(tr("Manual Merge"), QVariant::fromValue(TeslaConflictResolver::ResolutionStrategy::ManualMerge));
        }

        combo->addItem(tr("Download as Separate Instance"), QVariant::fromValue(TeslaConflictResolver::ResolutionStrategy::DownloadAsSeparate));

        // Default selection based on timestamps
        if (conflict.localModified > conflict.remoteModified) {
            combo->setCurrentIndex(0); // Keep Local
        } else {
            combo->setCurrentIndex(1); // Keep Cloud
        }

        m_table->setCellWidget(i, 6, combo);
        connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this, i, conflict](int index) {
                    auto combo = qobject_cast<QComboBox*>(m_table->cellWidget(i, 6));
                    if (combo) {
                        auto strategy = combo->currentData().value<TeslaConflictResolver::ResolutionStrategy>();
                        m_resolutions[conflict.filePath] = strategy;
                        emit resolutionChosen(conflict.filePath, strategy);
                    }
                });

        // Initialize resolution map
        auto defaultStrategy = combo->currentData().value<TeslaConflictResolver::ResolutionStrategy>();
        m_resolutions[conflict.filePath] = defaultStrategy;
    }
}

QMap<QString, TeslaConflictResolver::ResolutionStrategy> TeslaConflictDialog::resolutions() const
{
    return m_resolutions;
}

void TeslaConflictDialog::onResolutionChanged(int row, int column)
{
    Q_UNUSED(row);
    Q_UNUSED(column);
    // Resolution changed - handled by combo box signal connection
}

void TeslaConflictDialog::onCompareClicked()
{
    // TODO: Implement compare functionality
    QMessageBox::information(this, tr("Compare"), tr("Compare functionality not yet implemented."));
}

void TeslaConflictDialog::onMergeClicked()
{
    // TODO: Implement merge functionality
    QMessageBox::information(this, tr("Merge"), tr("Merge functionality not yet implemented."));
}