// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

// MailController 单元测试:
//   - Q_PROPERTY 与聚合状态由私有总线上的 FakeMail 服务驱动;
//   - openMailClient 的 ApplicationManager1 路径与 StartServiceByName
//     回退路径均通过假服务覆盖, 不触碰真实桌面环境;
//   - 服务离线时保留最近一次缓存摘要(产品约定);
//   - 250ms 防抖、扫描期置脏延迟、重复刷新忽略等时序行为依赖
//     -fno-access-control 直接断言内部状态, 保证确定性。

#include "dsputils.h"
#include "mailcontroller.h"

class MailControllerTest : public DspTest { };

TEST_F(MailControllerTest, initialStateNotConfigured)
{
    MailController controller;   // 构造即发起首次扫描

    EXPECT_TRUE(waitFor([&] { return !controller.m_scanning; }));

    EXPECT_FALSE(controller.mailConfigured());
    EXPECT_EQ(controller.unreadCount(), 0);
    // 未配置时无有效未读数, 文本显示为破折号
    EXPECT_FALSE(controller.unreadCountValid());
    EXPECT_EQ(controller.unreadCountText(), QStringLiteral("—"));
    EXPECT_TRUE(controller.latestSubject().isEmpty());
    EXPECT_TRUE(controller.latestSender().isEmpty());
    EXPECT_EQ(controller.clientName(), QString());
    EXPECT_EQ(controller.primaryAccount(), QString());
}

TEST_F(MailControllerTest, scanUpdatesProperties)
{
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"acc-1\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":9}");
    mailData()->mailsJson = QStringLiteral(
        "{\"mails\":[{\"subject\":\"hello\",\"from\":\"a@b.com\",\"fromName\":\"A\","
        "\"date\":\"2026-01-01 08:00:00\",\"unread\":true}]}");

    MailController controller;
    EXPECT_TRUE(waitFor([&] { return controller.unreadCount() == 9; }));

    EXPECT_TRUE(controller.mailConfigured());
    EXPECT_TRUE(controller.unreadCountValid());
    EXPECT_EQ(controller.unreadCountText(), QStringLiteral("9"));
    EXPECT_EQ(controller.latestSubject(), QStringLiteral("hello"));
    EXPECT_EQ(controller.latestSender(), QStringLiteral("A"));
    EXPECT_EQ(controller.clientName(), QStringLiteral("Mail"));
    EXPECT_EQ(controller.primaryAccount(), QStringLiteral("acc-1"));
}

TEST_F(MailControllerTest, unreadCountTextInvalidShowsDash)
{
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");
    mailData()->unreadJson = QStringLiteral("junk");

    MailController controller;
    EXPECT_TRUE(waitFor([&] { return controller.mailConfigured(); }));

    EXPECT_FALSE(controller.unreadCountValid());
    EXPECT_EQ(controller.unreadCountText(), QStringLiteral("—"));
}

TEST_F(MailControllerTest, qpropertyContract)
{
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":3}");

    MailController controller;
    EXPECT_TRUE(waitFor([&] { return controller.unreadCount() == 3; }));

    // 全部属性可通过 QObject::property 元对象协议读取
    EXPECT_EQ(controller.property("mailConfigured").toBool(), true);
    EXPECT_EQ(controller.property("unreadCount").toInt(), 3);
    EXPECT_EQ(controller.property("unreadCountValid").toBool(), true);
    EXPECT_EQ(controller.property("unreadCountText").toString(), QStringLiteral("3"));
    EXPECT_EQ(controller.property("latestSubject").toString(), QString());
    EXPECT_EQ(controller.property("latestSender").toString(), QString());
    EXPECT_EQ(controller.property("clientName").toString(), QStringLiteral("Mail"));
    EXPECT_EQ(controller.property("primaryAccount").toString(), QStringLiteral("a1"));
}

TEST_F(MailControllerTest, openMailClientViaDdeAm)
{
    // 默认路径: 经 dde-am 拉起（activation 由 dde-am/AM1 统一处理）
    MailController controller;
    EXPECT_TRUE(waitFor([&] { return !controller.m_scanning; }));

    QStringList captured;
    int delegateCalls = 0;
    controller.setLauncher([&](const QStringList &args) {
        captured = args;
        ++delegateCalls;
        return true;
    });

    controller.openMailClient();
    EXPECT_TRUE(waitFor([&] { return delegateCalls == 1; }));
    EXPECT_TRUE(captured.contains(QStringLiteral("--by-user")));
    EXPECT_TRUE(captured.contains(QStringLiteral("deepin-mail")));
    EXPECT_FALSE(captured.contains(QStringLiteral("-e")));
}

TEST_F(MailControllerTest, launchMailClientFailsSilentlyWithoutDdeAm)
{
    // dde-am 委托失败 → 仅告警，不回退其他拉起通道（dde-am 即 AM1 封装）
    MailController controller;
    EXPECT_TRUE(waitFor([&] { return !controller.m_scanning; }));
    controller.setLauncher([](const QStringList &) { return false; });

    controller.launchMailClient();
    pumpEvents(200);
    SUCCEED();
}

TEST_F(MailControllerTest, openMailClientFallbackStartService)
{
    // dde-am 与 AM1 均不可用, 但 org.deepin.mail 名称已注册 → StartServiceByName 成功
    installMailService(MailServiceNameOnly);

    MailController controller;
    EXPECT_TRUE(waitFor([&] { return !controller.m_scanning; }));
    controller.setLauncher([](const QStringList &) { return false; });

    controller.openMailClient();
    pumpEvents(200);
    EXPECT_TRUE(bus().interface()->isServiceRegistered(QStringLiteral("org.deepin.mail")));
}

TEST_F(MailControllerTest, openMailClientFallbackStartServiceFails)
{
    // dde-am/AM1/mail 服务都不存在 → 回退启动失败, 仅告警不崩溃
    MailController controller;
    EXPECT_TRUE(waitFor([&] { return !controller.m_scanning; }));
    controller.setLauncher([](const QStringList &) { return false; });

    controller.openMailClient();
    pumpEvents(200);
    SUCCEED();
}

TEST_F(MailControllerTest, offlineKeepsCachedSummary)
{
    // 邮箱主窗口未打开(服务离线)时, 卡片保留最近一次成功扫描的缓存摘要
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":5}");
    mailData()->mailsJson = QStringLiteral(
        "{\"mails\":[{\"subject\":\"cached mail\",\"from\":\"a@b.com\","
        "\"date\":\"2026-01-01 08:00:00\",\"unread\":true}]}");

    MailController controller;
    EXPECT_TRUE(waitFor([&] { return controller.unreadCount() == 5; }));
    EXPECT_EQ(controller.latestSubject(), QStringLiteral("cached mail"));

    // 观察重扫完成(离线快照不会改变状态, 用扫描计数器同步)
    int scans = 0;
    QObject::connect(controller.m_prober, &MailProber::scanComplete,
                     [&scans](const MailSnapshot &) { ++scans; });

    // 服务下线 → 监视器置脏 → 防抖重扫得到离线快照 → 缓存不被清空
    releaseMailService();
    EXPECT_TRUE(waitFor([&] { return scans >= 1; }));
    pumpEvents(300);

    EXPECT_TRUE(controller.mailConfigured());
    EXPECT_EQ(controller.unreadCount(), 5);
    EXPECT_TRUE(controller.unreadCountValid());
    EXPECT_EQ(controller.latestSubject(), QStringLiteral("cached mail"));
}

TEST_F(MailControllerTest, dirtyDuringScanDefersRefresh)
{
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":0}");

    MailController controller;
    // 构造后尚未进入事件循环 → 首扫仍在进行
    ASSERT_TRUE(controller.m_scanning);
    // 扫描期间的置脏不允许立即启动防抖定时器
    controller.markStateDirty();
    EXPECT_FALSE(controller.m_debounceTimer->isActive());

    EXPECT_TRUE(waitFor([&] { return controller.unreadCount() == 0 && !controller.m_scanning; }));

    // 扫描结束后脏标记兑现: 防抖到期重扫, 拿到新数据
    mailData()->unreadJson = QStringLiteral("{\"count\":2}");
    EXPECT_TRUE(waitFor([&] { return controller.unreadCount() == 2; }));
}

TEST_F(MailControllerTest, dirtyAfterScanTriggersRescanAndSignal)
{
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":0}");

    int stateChanges = 0;
    int scans = 0;
    MailController controller;   // 构造即发起首扫(异步)
    // 计数器在首扫完成前挂接, 捕获全部扫描与状态变化
    QObject::connect(&controller, &MailController::mailStateChanged,
                     [&stateChanges] { ++stateChanges; });
    QObject::connect(controller.m_prober, &MailProber::scanComplete,
                     [&scans](const MailSnapshot &) { ++scans; });

    EXPECT_TRUE(waitFor([&] { return !controller.m_scanning; }));
    // 首扫结果与初始默认状态不同 → 已发一次状态变化
    EXPECT_EQ(stateChanges, 1);
    EXPECT_EQ(scans, 1);

    // 空闲时置脏 → 立即启动防抖 → 重扫发现新数据
    mailData()->unreadJson = QStringLiteral("{\"count\":5}");
    controller.markStateDirty();
    EXPECT_TRUE(waitFor([&] { return controller.unreadCount() == 5; }));
    EXPECT_EQ(stateChanges, 2);
    EXPECT_EQ(scans, 2);

    // 数据未变 → 重扫但不再发信号
    controller.markStateDirty();
    EXPECT_TRUE(waitFor([&] { return scans == 3; }));
    EXPECT_EQ(stateChanges, 2);
}

TEST_F(MailControllerTest, refreshTimerActiveAndInterval)
{
    // 60s 兜底轮询定时器在构造后应自动启动
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":0}");

    MailController controller;
    EXPECT_TRUE(waitFor([&] { return !controller.m_scanning; }));

    EXPECT_TRUE(controller.m_refreshTimer->isActive());
    EXPECT_EQ(controller.m_refreshTimer->interval(), 60 * 1000);
    EXPECT_FALSE(controller.m_refreshTimer->isSingleShot());
}

TEST_F(MailControllerTest, newMailReceivedSlotTriggersRescan)
{
    // 模拟 NewMailReceived DBus 信号到达（调用 markStateDirty 槽）
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":0}");

    MailController controller;
    EXPECT_TRUE(waitFor([&] { return controller.unreadCount() == 0; }));

    // 新邮件到达 → 服务端推送 NewMailReceived → controller.markStateDirty()
    mailData()->unreadJson = QStringLiteral("{\"count\":3}");
    controller.markStateDirty();

    // 防抖 250ms 后重扫拿到新数据
    EXPECT_TRUE(waitFor([&] { return controller.unreadCount() == 3; }));
}

TEST_F(MailControllerTest, refreshMailStateIgnoredWhileScanning)
{
    MailController controller;   // 首扫进行中
    ASSERT_TRUE(controller.m_scanning);

    int scans = 0;
    QObject::connect(controller.m_prober, &MailProber::scanComplete,
                     [&scans](const MailSnapshot &) { ++scans; });

    controller.refreshMailState();   // 扫描中重复刷新 → 忽略
    EXPECT_TRUE(waitFor([&] { return scans == 1; }));
    pumpEvents(300);   // 若未被忽略, 这里会出现第二次扫描
    EXPECT_EQ(scans, 1);
}
