// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "mailprober.h"
#include "maillog.h"

#include <QDBusServiceWatcher>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QDebug>

// DBus constants
static constexpr auto DBusService = "org.freedesktop.DBus";
static constexpr auto DBusPath = "/org/freedesktop/DBus";
static constexpr auto DBusInterface = "org.freedesktop.DBus";
static constexpr auto MailService = "org.deepin.mail";
static constexpr auto MailPath = "/org/deepin/mail";
static constexpr auto MailInterface = "org.deepin.mail";

// 展示文本长度上限：主题/发件人超长时截断，避免异常载荷撑爆任务栏卡片
static constexpr int kMaxDisplayLength = 100;

QVariantMap MailProber::parseJsonToMap(const QString &jsonText)
{
    if (jsonText.isEmpty()) {
        return {};
    }

    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError) {
        return {};
    }

    return doc.toVariant().toMap();
}

QStringList MailProber::parseAccountIdsFromJson(const QString &jsonText)
{
    const QVariantMap root = parseJsonToMap(jsonText);
    const QVariantList accounts = root.value(QStringLiteral("accounts")).toList();

    QStringList accountIds;
    for (const QVariant &accountVar : accounts) {
        const QVariantMap account = accountVar.toMap();
        const QString id = account.value(QStringLiteral("id")).toString();
        if (!id.isEmpty()) {
            accountIds << id;
        }
    }

    return accountIds;
}

int MailProber::parseUnreadCountFromJson(const QString &jsonText, bool *ok)
{
    if (ok) *ok = false;

    const QVariantMap root = parseJsonToMap(jsonText);
    const QVariant countVar = root.value(QStringLiteral("count"));
    if (countVar.canConvert<int>()) {
        if (ok) *ok = true;
        return countVar.toInt();
    }

    return 0;
}

QString MailProber::sanitizeOneLine(const QString &raw)
{
    QString text;
    text.reserve(raw.size());
    for (const QChar ch : raw) {
        // 换行/制表等控制字符统一折叠为空格，其余控制字符丢弃
        if (ch.isSpace()) {
            text.append(QLatin1Char(' '));
        } else if (ch.unicode() >= 0x20 && ch.unicode() != 0x7F) {
            text.append(ch);
        }
    }

    text = text.simplified();
    if (text.size() > kMaxDisplayLength) {
        text = text.left(kMaxDisplayLength) + QChar(0x2026);   // …
    }
    return text;
}

bool MailProber::parseLatestUnreadMail(const QString &jsonText,
                                       QString *subject,
                                       QString *sender,
                                       QString *date)
{
    if (subject) subject->clear();
    if (sender) sender->clear();
    if (date) date->clear();

    // GetMails 按新到旧返回邮件头列表；在未读邮件中取日期最新的一封，
    // 不依赖服务端的排序约定。
    const QVariantMap root = parseJsonToMap(jsonText);
    const QVariantList mails = root.value(QStringLiteral("mails")).toList();

    QString bestSubject;
    QString bestSender;
    QString bestDate;
    bool found = false;

    for (const QVariant &mailVar : mails) {
        const QVariantMap mail = mailVar.toMap();
        if (!mail.value(QStringLiteral("unread")).toBool()) {
            continue;
        }

        const QString mailDate = mail.value(QStringLiteral("date")).toString();
        if (found && mailDate <= bestDate) {
            continue;
        }

        found = true;
        bestDate = mailDate;
        bestSubject = mail.value(QStringLiteral("subject")).toString();

        // 发件人：昵称优先（fromName），否则使用邮箱前缀（from 去掉 @ 之后部分）
        QString fromName = mail.value(QStringLiteral("fromName")).toString();
        if (fromName.isEmpty()) {
            const QString from = mail.value(QStringLiteral("from")).toString();
            fromName = from.section(QLatin1Char('@'), 0, 0);
        }
        bestSender = fromName;
    }

    if (!found) {
        return false;
    }

    if (subject) *subject = sanitizeOneLine(bestSubject);
    if (sender) *sender = sanitizeOneLine(bestSender);
    if (date) *date = bestDate;
    return true;
}

MailProber::MailProber(QObject *parent)
    : QObject(parent)
{
    auto *watcher = new QDBusServiceWatcher(
        QLatin1String(MailService),
        QDBusConnection::sessionBus(),
        QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForUnregistration,
        this);

    connect(watcher, &QDBusServiceWatcher::serviceRegistered,
            this, [this]() {
        emit serviceAppeared();
        emit propertiesChanged();
    });

    connect(watcher, &QDBusServiceWatcher::serviceUnregistered,
            this, [this]() {
        emit serviceVanished();
        emit propertiesChanged();
    });
}

MailProber::~MailProber() = default;

void MailProber::requestScan()
{
    // Check whether the mail service is actually running before querying it,
    // so a scan never auto-activates the mail application.
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QLatin1String(DBusService), QLatin1String(DBusPath),
        QLatin1String(DBusInterface), QStringLiteral("NameHasOwner"));
    msg << QLatin1String(MailService);

    QDBusPendingCall call = QDBusConnection::sessionBus().asyncCall(msg);
    auto *watcher = new QDBusPendingCallWatcher(call, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        QDBusPendingReply<bool> reply = *w;
        if (!reply.isValid() || !reply.value()) {
            // 服务离线：configured=false 由 MailController 决定是否沿用缓存摘要
            qCDebug(logDdeMail) << "Mail service offline, emitting offline snapshot";
            MailSnapshot snapshot;
            snapshot.configured = false;
            snapshot.serviceOnline = false;
            emit scanComplete(snapshot);
            return;
        }
        queryAccounts();
    });
}

void MailProber::queryAccounts()
{
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QLatin1String(MailService), QLatin1String(MailPath),
        QLatin1String(MailInterface), QStringLiteral("GetAccounts"));

    QDBusPendingCall call = QDBusConnection::sessionBus().asyncCall(msg);
    auto *watcher = new QDBusPendingCallWatcher(call, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        onAccountsReply(w);
    });
}

void MailProber::onAccountsReply(QDBusPendingCallWatcher *watcher)
{
    watcher->deleteLater();
    QDBusPendingReply<QString> reply = *watcher;

    if (!reply.isValid()) {
        qCWarning(logDdeMail) << "GetAccounts DBus error:" << reply.error().message();
        MailSnapshot snapshot;
        snapshot.configured = false;
        snapshot.serviceOnline = true;
        emit scanComplete(snapshot);
        return;
    }

    const QStringList accountIds = parseAccountIdsFromJson(reply.value());
    if (accountIds.isEmpty()) {
        qCDebug(logDdeMail) << "No mail accounts configured";
        MailSnapshot snapshot;
        snapshot.configured = false;
        snapshot.serviceOnline = true;
        emit scanComplete(snapshot);
        return;
    }

    // Has at least one account — query unread count for each one.
    m_pendingSnapshot = MailSnapshot();
    m_pendingSnapshot.configured = true;
    m_pendingSnapshot.serviceOnline = true;
    m_pendingSnapshot.clientName = QStringLiteral("Mail");
    m_pendingSnapshot.primaryAccount = accountIds.first();
    m_accumulatedUnread = 0;
    m_allUnreadOk = true;
    m_bestMailDate.clear();
    m_pendingUnread = accountIds.size();
    m_pendingMails = 0;

    for (const QString &accountId : accountIds) {
        QDBusMessage msg = QDBusMessage::createMethodCall(
            QLatin1String(MailService), QLatin1String(MailPath),
            QLatin1String(MailInterface), QStringLiteral("GetUnread"));
        msg << accountId;

        QDBusPendingCall call = QDBusConnection::sessionBus().asyncCall(msg);
        auto *w = new QDBusPendingCallWatcher(call, this);
        connect(w, &QDBusPendingCallWatcher::finished, this,
                [this, accountId](QDBusPendingCallWatcher *pw) {
            onUnreadReply(pw, accountId);
        });
    }
}

void MailProber::onUnreadReply(QDBusPendingCallWatcher *watcher, const QString &accountId)
{
    watcher->deleteLater();
    QDBusPendingReply<QString> reply = *watcher;

    if (reply.isValid()) {
        bool ok = false;
        const int count = parseUnreadCountFromJson(reply.value(), &ok);
        if (!ok) {
            m_allUnreadOk = false;
            qCWarning(logDdeMail) << "Failed to parse unread count JSON for account" << accountId;
        } else if (count > 0) {
            // 存在未读邮件：追加查询收件箱邮件头，提取最新一封的主题与发件人。
            // GetMails 失败只影响摘要内容，不影响未读数角标的可信度。
            m_pendingMails++;
            requestMails(accountId);
        }
        m_accumulatedUnread += qMax(0, count);
    } else {
        m_allUnreadOk = false;
        qCWarning(logDdeMail) << "GetUnread DBus error for account" << accountId
                              << ":" << reply.error().message();
    }

    m_pendingUnread--;
    maybeFinishScan();
}

void MailProber::requestMails(const QString &accountId)
{
    // folderName 为空表示收件箱；limit 上限 100，仅取邮件头，开销可控
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QLatin1String(MailService), QLatin1String(MailPath),
        QLatin1String(MailInterface), QStringLiteral("GetMails"));
    msg << accountId << QString() << 100;

    QDBusPendingCall call = QDBusConnection::sessionBus().asyncCall(msg);
    auto *w = new QDBusPendingCallWatcher(call, this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *pw) {
        onMailsReply(pw);
    });
}

void MailProber::onMailsReply(QDBusPendingCallWatcher *watcher)
{
    watcher->deleteLater();
    QDBusPendingReply<QString> reply = *watcher;

    if (reply.isValid()) {
        QString subject;
        QString sender;
        QString date;
        if (parseLatestUnreadMail(reply.value(), &subject, &sender, &date)
            && (m_bestMailDate.isEmpty() || date > m_bestMailDate)) {
            m_bestMailDate = date;
            m_pendingSnapshot.latestSubject = subject;
            m_pendingSnapshot.latestSender = sender;
        }
    } else {
        qCWarning(logDdeMail) << "GetMails DBus error:" << reply.error().message();
    }

    m_pendingMails--;
    maybeFinishScan();
}

void MailProber::maybeFinishScan()
{
    if (m_pendingUnread > 0 || m_pendingMails > 0) {
        return;
    }

    // All queries have reported — finalize the snapshot.
    m_pendingSnapshot.unreadCount = m_accumulatedUnread;
    m_pendingSnapshot.unreadCountValid = m_allUnreadOk;

    emit scanComplete(m_pendingSnapshot);
}
