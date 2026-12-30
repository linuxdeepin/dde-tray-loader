// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pluginmanagerintegration_p.h"
#include "plugin.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QtTest>

class XembedMoveTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void missingOrigin()
    {
        Plugin::PluginManagerIntegration manager;
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!manager.moveXembedWindow(42, "tray", "missing"));
        QVERIFY(timer.elapsed() < 1000);
    }

    void missingSurface()
    {
        QWindow window;
        auto *plugin = Plugin::EmbedPlugin::get(&window);
        bool moved = false;
        plugin->requestMoveXembedWindow(42, moved);
        QVERIFY(!moved);
    }
};

QTEST_MAIN(XembedMoveTest)
#include "xembedmove.moc"
