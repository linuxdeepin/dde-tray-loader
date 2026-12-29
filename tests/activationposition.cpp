// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "activationposition.h"

#include <QtTest>

class ActivationPositionTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // A 2560x1440 screen at 1.25 next to a 3456x2234 one at 1.75: XWayland
    // shows both at 1.75.
    void mixedScales()
    {
        const QRect desktop(0, 0, 4022, 1276);
        const QSize root(7039, 2233);
        QCOMPARE(tray::desktopToX11({1806, 998}, desktop, root), QPoint(3161, 1747));
        QCOMPARE(tray::desktopToX11({2048, 0}, desktop, root), QPoint(3584, 0));
    }

    void unscaled()
    {
        QCOMPARE(tray::desktopToX11({100, 200}, {0, 0, 1920, 1080}, {1920, 1080}), QPoint(100, 200));
    }

    // Sizes and positions of XWayland 24.1 in Treeland: the outputs of the X
    // screen start at -1792 and at 875.
    void desktopNotAtOrigin()
    {
        QCOMPARE(tray::desktopToX11({0, 64}, {-1024, 0, 1755, 576}, {1280, 1008}), QPoint(0, 112));
        const QPoint left = tray::desktopToX11({-1024, 0}, {-1024, 0, 1755, 576}, {1280, 1008});
        QVERIFY(qAbs(left.x() + 1792) <= 1);
        QCOMPARE(tray::desktopToX11({500, 0}, {500, 0, 1755, 576}, {3947, 1008}), QPoint(875, 0));
    }

    void unknownSizes()
    {
        QCOMPARE(tray::desktopToX11({100, 200}, {0, 0, 1920, 1080}, {}), QPoint());
        QCOMPARE(tray::desktopToX11({100, 200}, {}, {1920, 1080}), QPoint());
    }
};

QTEST_APPLESS_MAIN(ActivationPositionTest)

#include "activationposition.moc"
