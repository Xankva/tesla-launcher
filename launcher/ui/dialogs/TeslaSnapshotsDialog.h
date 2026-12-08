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

class QLabel;
class QPushButton;
class QTableWidget;
class MinecraftInstance;

//! Snapshot history for one cloud instance: list, restore, delete.
class TeslaSnapshotsDialog : public QDialog {
    Q_OBJECT

   public:
    explicit TeslaSnapshotsDialog(MinecraftInstance* instance, QWidget* parent = nullptr);

   private slots:
    void refresh();
    void restoreSelected();
    void deleteSelected();

   private:
    int selectedRevision() const;

    MinecraftInstance* m_instance = nullptr;
    QTableWidget* m_table = nullptr;
    QLabel* m_statusLabel = nullptr;
    QPushButton* m_restoreButton = nullptr;
    QPushButton* m_deleteButton = nullptr;
};
