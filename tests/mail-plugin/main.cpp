// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

// Mail 托盘卡片插件单元测试入口。
// 测试须以 --gtest_filter=<Mail 套件> 运行（见 tests/CMakeLists.txt）：
// dsputils.h 的静态引导仅在过滤命中本目录套件时接管私有会话总线，
// 无过滤地运行整个二进制会因无法获得私有总线而失败。

#include <QApplication>

#include <gtest/gtest.h>

int main(int argc, char *argv[])
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
