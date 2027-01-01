#pragma once

#include <QDialog>

namespace desktop {
// One read-only snapshot. The dialog deletes itself and its contents on close.
QDialog* bundleReader(const QString& path, QWidget* parent = nullptr);
} // namespace desktop
