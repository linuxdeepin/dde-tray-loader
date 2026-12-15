// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>
#include <QMetaType>
#include <QString>
#include <QStringList>

// 一次扫描得到的邮件卡片快照。所有字段面向展示层原始数据，
// 文案组装与翻译由 QML 侧完成。
struct MailSnapshot
{
    bool configured = false;       // 已配置至少 1 个邮箱账号
    bool serviceOnline = false;    // 扫描时 org.deepin.mail 服务是否在线
    int unreadCount = 0;           // 全部账号未读总数
    bool unreadCountValid = false; // 未读数是否完整可信（任一账号查询失败即为 false）
    QString latestSubject;         // 最新未读邮件主题（已清洗为单行安全文本）
    QString latestSender;          // 最新未读邮件发件人（昵称优先，否则邮箱前缀）
    QString clientName;
    QString primaryAccount;
};

Q_DECLARE_METATYPE(MailSnapshot)

class QDBusPendingCallWatcher;

class MailProber : public QObject
{
    Q_OBJECT

public:
    explicit MailProber(QObject *parent = nullptr);
    ~MailProber() override;

    // Async scan of the mail service. Results delivered via scanComplete().
    // Safe to call from the GUI thread — all DBus I/O is async.
    void requestScan();

    // 从 GetMails 应答 JSON 中提取最新一封未读邮件的主题/发件人/日期。
    // subject/sender/date 允许为空指针；找到未读邮件返回 true。
    static bool parseLatestUnreadMail(const QString &jsonText,
                                      QString *subject,
                                      QString *sender,
                                      QString *date = nullptr);

    // 清洗外部邮件文本为单行安全文本：去除控制字符、折叠空白、
    // 限制长度，避免异常载荷破坏任务栏布局（安全需求）。
    static QString sanitizeOneLine(const QString &raw);

signals:
    void propertiesChanged();
    void serviceAppeared();
    void serviceVanished();
    void scanComplete(const MailSnapshot &snapshot);

private slots:
    void onAccountsReply(QDBusPendingCallWatcher *watcher);
    void onUnreadReply(QDBusPendingCallWatcher *watcher, const QString &accountId);
    void onMailsReply(QDBusPendingCallWatcher *watcher);

private:
    void queryAccounts();
    void requestMails(const QString &accountId);
    void maybeFinishScan();

    static QVariantMap parseJsonToMap(const QString &jsonText);
    static QStringList parseAccountIdsFromJson(const QString &jsonText);
    static int parseUnreadCountFromJson(const QString &jsonText, bool *ok = nullptr);

    // In-flight scan state. MailController guarantees requestScan() is not
    // reissued before the previous scanComplete().
    MailSnapshot m_pendingSnapshot;
    int m_pendingUnread = 0;    // 待返回的 GetUnread 调用数
    int m_pendingMails = 0;     // 待返回的 GetMails 调用数（仅有未读的账号发起）
    int m_accumulatedUnread = 0;
    bool m_allUnreadOk = true;
    QString m_bestMailDate;     // 跨账号比较最新未读邮件（yyyy-MM-dd hh:mm:ss 可字典序比较）
};
