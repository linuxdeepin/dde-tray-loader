// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

// MailProber 单元测试:
//   - 静态 JSON 解析函数直接构造输入验证(无需打桩);
//   - 异步 DBus 扫描在私有总线 + FakeMail 服务上覆盖
//     正常应答 / 错误应答 / 载荷异常 / 服务缺席等分支;
//   - 最新未读邮件摘要(GetMails)的提取、跨账号择新与失败降级。

#include "dsputils.h"

class MailProberTest : public DspTest { };

TEST_F(MailProberTest, parseJsonToMapBasics)
{
    // 空串 / 非法 JSON / 数组载荷都不产生映射
    EXPECT_TRUE(MailProber::parseJsonToMap(QString()).isEmpty());
    EXPECT_TRUE(MailProber::parseJsonToMap(QStringLiteral("not-json")).isEmpty());
    EXPECT_TRUE(MailProber::parseJsonToMap(QStringLiteral("[1,2]")).isEmpty());

    const QVariantMap map = MailProber::parseJsonToMap(
        QStringLiteral("{\"count\":3,\"name\":\"mail\"}"));
    EXPECT_EQ(map.value(QStringLiteral("count")).toInt(), 3);
    EXPECT_EQ(map.value(QStringLiteral("name")).toString(), QStringLiteral("mail"));
}

TEST_F(MailProberTest, parseAccountIdsFromJsonBasics)
{
    EXPECT_TRUE(MailProber::parseAccountIdsFromJson(QString()).isEmpty());
    EXPECT_TRUE(MailProber::parseAccountIdsFromJson(QStringLiteral("broken")).isEmpty());
    EXPECT_TRUE(MailProber::parseAccountIdsFromJson(QStringLiteral("{}")).isEmpty());

    // 空 id 被跳过, 其余账号按顺序提取
    const QStringList ids = MailProber::parseAccountIdsFromJson(QStringLiteral(
        "{\"accounts\":[{\"id\":\"a1\"},{\"id\":\"\"},{\"name\":\"x\"},{\"id\":\"a2\"}]}"));
    EXPECT_EQ(ids, (QStringList{ QStringLiteral("a1"), QStringLiteral("a2") }));
}

TEST_F(MailProberTest, parseUnreadCountFromJsonBasics)
{
    bool ok = false;
    EXPECT_EQ(MailProber::parseUnreadCountFromJson(QStringLiteral("{\"count\":5}"), &ok), 5);
    EXPECT_TRUE(ok);

    // 字符串数字可转换
    ok = false;
    EXPECT_EQ(MailProber::parseUnreadCountFromJson(QStringLiteral("{\"count\":\"7\"}"), &ok), 7);
    EXPECT_TRUE(ok);

    // 缺少 count 字段
    ok = true;
    EXPECT_EQ(MailProber::parseUnreadCountFromJson(QStringLiteral("{}"), &ok), 0);
    EXPECT_FALSE(ok);

    // 非法 JSON
    ok = true;
    EXPECT_EQ(MailProber::parseUnreadCountFromJson(QStringLiteral("junk"), &ok), 0);
    EXPECT_FALSE(ok);

    // ok 出参允许为空
    EXPECT_EQ(MailProber::parseUnreadCountFromJson(QStringLiteral("{\"count\":2}")), 2);
}

TEST_F(MailProberTest, parseLatestUnreadMailBasics)
{
    QString subject;
    QString sender;
    QString date;

    // 非法载荷 / 空列表 / 全部已读 → 未找到
    EXPECT_FALSE(MailProber::parseLatestUnreadMail(QString(), &subject, &sender, &date));
    EXPECT_FALSE(MailProber::parseLatestUnreadMail(QStringLiteral("junk"), &subject, &sender, &date));
    EXPECT_FALSE(MailProber::parseLatestUnreadMail(QStringLiteral("{\"mails\":[]}"), &subject, &sender, &date));
    EXPECT_FALSE(MailProber::parseLatestUnreadMail(QStringLiteral(
        "{\"mails\":[{\"subject\":\"s\",\"unread\":false}]}"), &subject, &sender, &date));
    EXPECT_TRUE(subject.isEmpty());
    EXPECT_TRUE(sender.isEmpty());

    // 在未读邮件中取日期最新的一封; 昵称(fromName)优先于邮箱前缀
    const QString json = QStringLiteral(
        "{\"mails\":["
        "{\"id\":30,\"subject\":\"newer read\",\"from\":\"a@x.com\",\"fromName\":\"Nick A\","
        "\"date\":\"2026-01-02 10:00:00\",\"unread\":false},"
        "{\"id\":20,\"subject\":\"older unread\",\"from\":\"b@x.com\",\"fromName\":\"Nick B\","
        "\"date\":\"2026-01-01 09:00:00\",\"unread\":true},"
        "{\"id\":10,\"subject\":\"oldest unread\",\"from\":\"c@x.com\","
        "\"date\":\"2025-12-31 08:00:00\",\"unread\":true}"
        "]}");
    EXPECT_TRUE(MailProber::parseLatestUnreadMail(json, &subject, &sender, &date));
    EXPECT_EQ(subject, QStringLiteral("older unread"));
    EXPECT_EQ(sender, QStringLiteral("Nick B"));
    EXPECT_EQ(date, QStringLiteral("2026-01-01 09:00:00"));

    // 无 fromName 字段(旧版服务) → 回退发件邮箱前缀
    const QString legacyJson = QStringLiteral(
        "{\"mails\":[{\"subject\":\"hi\",\"from\":\"alice@example.com\","
        "\"date\":\"2026-01-03 08:00:00\",\"unread\":true}]}");
    EXPECT_TRUE(MailProber::parseLatestUnreadMail(legacyJson, &subject, &sender));
    EXPECT_EQ(subject, QStringLiteral("hi"));
    EXPECT_EQ(sender, QStringLiteral("alice"));

    // 出参允许为空
    EXPECT_TRUE(MailProber::parseLatestUnreadMail(legacyJson, nullptr, nullptr, nullptr));
}

TEST_F(MailProberTest, sanitizeOneLineBasics)
{
    // 换行/制表折叠为空格并压缩连续空白
    EXPECT_EQ(MailProber::sanitizeOneLine(QStringLiteral("a\nb\r\nc\td")),
              QStringLiteral("a b c d"));
    // 控制字符被丢弃（转义分段书写，避免 \x 十六进制贪婪吞并后续字符）
    EXPECT_EQ(MailProber::sanitizeOneLine(QStringLiteral("a\x01" "\x7F" "b")),
              QStringLiteral("ab"));
    // 首尾空白去除
    EXPECT_EQ(MailProber::sanitizeOneLine(QStringLiteral("  hello  ")), QStringLiteral("hello"));
    // 超长截断
    const QString longText(300, QChar::fromLatin1('x'));
    const QString sanitized = MailProber::sanitizeOneLine(longText);
    EXPECT_EQ(sanitized.size(), 101);   // 100 字符 + 省略号
    EXPECT_TRUE(sanitized.endsWith(QChar(0x2026)));
}

TEST_F(MailProberTest, requestScanServiceAbsent)
{
    MailProber prober;
    ScanCollector collector;
    collector.arm(&prober);

    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));

    EXPECT_FALSE(collector.snapshot.configured);
    EXPECT_FALSE(collector.snapshot.serviceOnline);
    EXPECT_FALSE(collector.snapshot.unreadCountValid);
    EXPECT_EQ(collector.snapshot.unreadCount, 0);
    EXPECT_TRUE(collector.snapshot.latestSubject.isEmpty());
    EXPECT_TRUE(collector.snapshot.latestSender.isEmpty());
    EXPECT_EQ(collector.snapshot.clientName, QString());
    EXPECT_EQ(collector.snapshot.primaryAccount, QString());

    // 服务缺席时扫描不得自动拉起 org.deepin.mail
    EXPECT_FALSE(bus().interface()->isServiceRegistered(QStringLiteral("org.deepin.mail")));
}

TEST_F(MailProberTest, requestScanGetAccountsError)
{
    // 名称已注册但对象无 GetAccounts 方法 → 服务在线但查询失败
    installMailService(MailServiceNameOnly);

    MailProber prober;
    ScanCollector collector;
    collector.arm(&prober);

    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));

    EXPECT_FALSE(collector.snapshot.configured);
    EXPECT_TRUE(collector.snapshot.serviceOnline);
    // 错误路径不携带 clientName / primaryAccount, 仅在扫描成功时填充
    EXPECT_EQ(collector.snapshot.clientName, QString());
    EXPECT_EQ(collector.snapshot.primaryAccount, QString());
}

TEST_F(MailProberTest, requestScanAccountsOnlyGetUnreadError)
{
    // 服务只有 GetAccounts, GetUnread 得到错误应答 → 未读数无效
    installMailService(MailServiceAccountsOnly);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");

    MailProber prober;
    ScanCollector collector;
    collector.arm(&prober);

    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));

    EXPECT_TRUE(collector.snapshot.configured);
    EXPECT_FALSE(collector.snapshot.unreadCountValid);
    EXPECT_EQ(collector.snapshot.unreadCount, 0);
    EXPECT_EQ(mailData()->mailsCalls, 0);   // 未读数不可信时不查询邮件摘要
}

TEST_F(MailProberTest, requestScanNoAccounts)
{
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[]}");

    MailProber prober;
    ScanCollector collector;
    collector.arm(&prober);

    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));

    EXPECT_FALSE(collector.snapshot.configured);
    EXPECT_TRUE(collector.snapshot.serviceOnline);
    EXPECT_EQ(mailData()->unreadCalls, 0);
}

TEST_F(MailProberTest, requestScanAggregatesUnreadAcrossAccounts)
{
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"},{\"id\":\"a2\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":4}");

    MailProber prober;
    ScanCollector collector;
    collector.arm(&prober);

    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));

    EXPECT_TRUE(collector.snapshot.configured);
    EXPECT_TRUE(collector.snapshot.unreadCountValid);
    EXPECT_EQ(collector.snapshot.unreadCount, 8);
    EXPECT_EQ(collector.snapshot.clientName, QStringLiteral("Mail"));
    EXPECT_EQ(collector.snapshot.primaryAccount, QStringLiteral("a1"));
    EXPECT_EQ(mailData()->unreadCalls, 2);
    // 每个有未读的账号都会追加一次 GetMails 查询最新未读摘要
    EXPECT_EQ(mailData()->mailsCalls, 2);
}

TEST_F(MailProberTest, requestScanNoUnreadMail)
{
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":0}");

    MailProber prober;
    ScanCollector collector;
    collector.arm(&prober);

    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));

    EXPECT_TRUE(collector.snapshot.configured);
    EXPECT_TRUE(collector.snapshot.unreadCountValid);
    EXPECT_EQ(collector.snapshot.unreadCount, 0);
    EXPECT_TRUE(collector.snapshot.latestSubject.isEmpty());
    // 无未读邮件时无需查询邮件摘要
    EXPECT_EQ(mailData()->mailsCalls, 0);
}

TEST_F(MailProberTest, requestScanExtractsLatestUnreadSummary)
{
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":2}");
    mailData()->mailsJson = QStringLiteral(
        "{\"mails\":["
        "{\"id\":12,\"subject\":\"weekly report\",\"from\":\"boss@corp.com\","
        "\"fromName\":\"The Boss\",\"date\":\"2026-01-05 09:30:00\",\"unread\":true},"
        "{\"id\":11,\"subject\":\"old\",\"from\":\"x@y.com\","
        "\"date\":\"2026-01-04 09:30:00\",\"unread\":true}"
        "]}");

    MailProber prober;
    ScanCollector collector;
    collector.arm(&prober);

    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));

    EXPECT_TRUE(collector.snapshot.unreadCountValid);
    EXPECT_EQ(collector.snapshot.unreadCount, 2);
    EXPECT_EQ(collector.snapshot.latestSubject, QStringLiteral("weekly report"));
    EXPECT_EQ(collector.snapshot.latestSender, QStringLiteral("The Boss"));
}

TEST_F(MailProberTest, requestScanMailsErrorKeepsCountValid)
{
    // GetMails 失败只影响摘要内容, 未读数角标仍然可信
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":4}");
    mailData()->failMailsIds = QStringList{ QStringLiteral("a1") };

    MailProber prober;
    ScanCollector collector;
    collector.arm(&prober);

    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));

    EXPECT_TRUE(collector.snapshot.configured);
    EXPECT_TRUE(collector.snapshot.unreadCountValid);
    EXPECT_EQ(collector.snapshot.unreadCount, 4);
    EXPECT_TRUE(collector.snapshot.latestSubject.isEmpty());
    EXPECT_TRUE(collector.snapshot.latestSender.isEmpty());
}

TEST_F(MailProberTest, requestScanLatestMailAcrossAccounts)
{
    // 多账号时摘要取日期最新的未读邮件
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"},{\"id\":\"a2\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":1}");
    mailData()->mailsJson = QStringLiteral(
        "{\"mails\":[{\"subject\":\"from a1\",\"from\":\"one@x.com\","
        "\"date\":\"2026-01-01 08:00:00\",\"unread\":true}]}");

    MailProber prober;
    ScanCollector collector;
    collector.arm(&prober);

    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));
    EXPECT_EQ(collector.snapshot.latestSubject, QStringLiteral("from a1"));

    // a2 出现更新的未读邮件 → 摘要切换到 a2
    collector.arrived = false;
    mailData()->mailsJson = QStringLiteral(
        "{\"mails\":[{\"subject\":\"from a2\",\"from\":\"two@x.com\","
        "\"fromName\":\"Two\",\"date\":\"2026-01-06 08:00:00\",\"unread\":true}]}");
    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));

    EXPECT_EQ(collector.snapshot.latestSubject, QStringLiteral("from a2"));
    EXPECT_EQ(collector.snapshot.latestSender, QStringLiteral("Two"));
}

TEST_F(MailProberTest, requestScanUnreadParseFailure)
{
    // GetUnread 应答有效但载荷不是 JSON → 解析失败, 未读数无效
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");
    mailData()->unreadJson = QStringLiteral("junk");

    MailProber prober;
    ScanCollector collector;
    collector.arm(&prober);

    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));

    EXPECT_TRUE(collector.snapshot.configured);
    EXPECT_FALSE(collector.snapshot.unreadCountValid);
    EXPECT_EQ(collector.snapshot.unreadCount, 0);
}

TEST_F(MailProberTest, requestScanUnreadErrorReply)
{
    // a2 的 GetUnread 得到错误应答: 已累加的有效值保留, 整体标记无效
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"},{\"id\":\"a2\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":4}");
    mailData()->failUnreadIds = QStringList{ QStringLiteral("a2") };

    MailProber prober;
    ScanCollector collector;
    collector.arm(&prober);

    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));

    EXPECT_TRUE(collector.snapshot.configured);
    EXPECT_FALSE(collector.snapshot.unreadCountValid);
    EXPECT_EQ(collector.snapshot.unreadCount, 4);
    EXPECT_EQ(mailData()->unreadCalls, 2);
}

TEST_F(MailProberTest, serviceWatcherSignals)
{
    MailProber prober;
    auto appeared = countSignal(&prober, &MailProber::serviceAppeared);
    auto vanished = countSignal(&prober, &MailProber::serviceVanished);
    auto props = countSignal(&prober, &MailProber::propertiesChanged);

    installMailService(MailServiceFull);
    EXPECT_TRUE(waitFor([&] { return *appeared == 1; }));
    EXPECT_EQ(*props, 1);

    releaseMailService();
    EXPECT_TRUE(waitFor([&] { return *vanished == 1; }));
    EXPECT_EQ(*props, 2);
}

TEST_F(MailProberTest, parseLatestUnreadMailPrefersFromName)
{
    // fromName 优先于邮箱前缀
    QString subject, sender, date;
    const QString json = QStringLiteral(
        "{\"mails\":[{\"subject\":\"s\",\"from\":\"zhangsan@example.com\","
        "\"fromName\":\"张三\",\"date\":\"2026-01-01 10:00:00\",\"unread\":true}]}");
    EXPECT_TRUE(MailProber::parseLatestUnreadMail(json, &subject, &sender, &date));
    EXPECT_EQ(sender, QStringLiteral("张三"));
}

TEST_F(MailProberTest, parseLatestUnreadMailFallsBackToEmailPrefix)
{
    // 无 fromName 时回退到邮箱前缀
    QString subject, sender, date;
    const QString json = QStringLiteral(
        "{\"mails\":[{\"subject\":\"s\",\"from\":\"lisi@example.com\","
        "\"fromName\":\"\",\"date\":\"2026-01-01 10:00:00\",\"unread\":true}]}");
    EXPECT_TRUE(MailProber::parseLatestUnreadMail(json, &subject, &sender, &date));
    EXPECT_EQ(sender, QStringLiteral("lisi"));
}

TEST_F(MailProberTest, requestScanEqualDatesFirstAccountWins)
{
    // 两账号都有未读邮件且日期相同 → 取第一个账号的邮件
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"},{\"id\":\"a2\"}]}");
    mailData()->unreadJson = QStringLiteral("{\"count\":1}");
    mailData()->mailsJson = QStringLiteral(
        "{\"mails\":[{\"subject\":\"from-a1\",\"from\":\"a1@x.com\","
        "\"fromName\":\"A1\",\"date\":\"2026-01-01 08:00:00\",\"unread\":true}]}");

    MailProber prober;
    ScanCollector collector;
    collector.arm(&prober);

    prober.requestScan();
    EXPECT_TRUE(waitFor([&] { return collector.arrived; }));

    EXPECT_EQ(collector.snapshot.latestSubject, QStringLiteral("from-a1"));
    EXPECT_EQ(collector.snapshot.latestSender, QStringLiteral("A1"));
}
