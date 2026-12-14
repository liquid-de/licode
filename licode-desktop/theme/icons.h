// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QColor>
#include <QIcon>
#include <QPixmap>

namespace Icons {

// Monochrome rendering of a themed icon in the given colour (Finder/Liquid style).
QPixmap tinted(const QString &name, const QColor &color, int size, qreal dpr);
QPixmap tinted(const QIcon &icon, const QColor &color, int size, qreal dpr);
QIcon glyph(const QString &name);

} // namespace Icons
