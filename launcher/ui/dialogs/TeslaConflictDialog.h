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
#include <QList>
#include "../../tesla/TeslaConflictResolver.h"

class QTableWidget;
class QPushButton;
class QLabel;
class QVBoxLayout;
class QHBoxLayout;
class QDialogButtonBox;

class TeslaConflictDialog : public QDialog
{
    Q_OBJECT
public:
    explicit TeslaConflictDialog(const QList<TeslaConflictResolver::ConflictSummary>& conflicts, QWidget* parent = nullptr);
    virtual ~TeslaConflictDialog() override;

    // Get the resolution chosen for each conflict
    QMap<QString, TeslaConflictResolver::ResolutionStrategy> resolutions() const;

signals:
    void resolutionChosen(const QString& filePath, TeslaConflictResolver::ResolutionStrategy strategy);

private slots:
    void onResolutionChanged(int row, int column);
    void onCompareClicked();
    void onMergeClicked();

private:
    void setupUI();
    void populateTable();

    QList<TeslaConflictResolver::ConflictSummary> m_conflicts;
    QTableWidget* m_table = nullptr;
    QDialogButtonBox* m_buttonBox = nullptr;
    QMap<QString, TeslaConflictResolver::ResolutionStrategy> m_resolutions;
};