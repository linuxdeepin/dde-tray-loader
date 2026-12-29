// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QPoint>
#include <QRect>
#include <QSize>

namespace tray {

// Converts a position on a Wayland desktop to the X screen of XWayland, which
// shows the whole desktop scaled by one factor, whatever the scale of each
// screen is. The origins are the same: XWayland does not move a desktop that
// does not start at (0, 0), its root window reaches from 0 to the right edge.
// Returns (0, 0) when either size is unknown.
inline QPoint desktopToX11(const QPoint &pos, const QRect &desktop, const QSize &rootWindow)
{
    const int right = desktop.x() + desktop.width();
    if (right <= 0 || rootWindow.width() <= 0)
        return {};

    const qreal scale = qreal(rootWindow.width()) / right;
    return QPoint(qRound(pos.x() * scale), qRound(pos.y() * scale));
}

}
