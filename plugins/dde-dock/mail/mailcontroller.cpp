// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "mailcontroller.h"
#include "mailprober.h"
#include "maillog.h"

#include <QDebug>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusPendingCallWatcher>
#include <QProcess>

namespace {
// 兜底轮询周期：信号驱动为主（UnreadCountChanged / NewMailReceived /
// 服务上下线监视），低频定时扫描仅用于信号丢失后的最终一致性兜底
constexpr int kRefreshIntervalMs = 60 * 1000;
}

MailController::MailController(QObject *parent)
    : QObject(parent)
    , m_prober(new MailProber(this))
{
    refreshMailState();

    connect(m_prober, &MailProber::propertiesChanged,
            this, &MailController::markStateDirty);
    connect(m_prober, &MailProber::scanComplete,
            this, &MailController::onScanComplete);
    connect(m_prober, &MailProber::serviceAppeared,
            this, [this]() { setServiceOnline(true); });
    connect(m_prober, &MailProber::serviceVanished,
            this, [this]() { setServiceOnline(false); });

    m_debounceTimer = new QTimer(this);
    m_debounceTimer->setSingleShot(true);
    m_debounceTimer->setInterval(250);
    connect(m_debounceTimer, &QTimer::timeout,
            this, &MailController::refreshMailState);

    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setInterval(kRefreshIntervalMs);
    connect(m_refreshTimer, &QTimer::timeout,
            this, &MailController::markStateDirty);
    m_refreshTimer->start();

    QDBusConnection::sessionBus().connect(
        QLatin1String("org.deepin.mail"),
        QLatin1String("/org/deepin/mail"),
        QLatin1String("org.deepin.mail"),
        QLatin1String("UnreadCountChanged"),
        this, SLOT(markStateDirty()));
    QDBusConnection::sessionBus().connect(
        QLatin1String("org.deepin.mail"),
        QLatin1String("/org/deepin/mail"),
        QLatin1String("org.deepin.mail"),
        QLatin1String("NewMailReceived"),
        this, SLOT(markStateDirty()));
}

MailController::~MailController() = default;

bool MailController::mailConfigured() const { return m_mailConfigured; }
int MailController::unreadCount() const { return m_unreadCount; }
bool MailController::unreadCountValid() const { return m_unreadCountValid; }

QString MailController::unreadCountText() const
{
    if (!m_unreadCountValid)
        return QStringLiteral("—");
    return QString::number(m_unreadCount);
}

QString MailController::latestSubject() const { return m_latestSubject; }
QString MailController::latestSender() const { return m_latestSender; }
QString MailController::clientName() const { return m_clientName; }
QString MailController::primaryAccount() const { return m_primaryAccount; }
bool MailController::mailServiceOnline() const { return m_serviceOnline; }

void MailController::setServiceOnline(bool online)
{
    if (m_serviceOnline == online)
        return;

    m_serviceOnline = online;
    qCDebug(logDdeMail) << "Mail service" << (online ? "online" : "offline");
    emit mailServiceOnlineChanged();
}

void MailController::markStateDirty()
{
    m_stateDirty = true;
    if (!m_scanning)
        m_debounceTimer->start();
}

void MailController::refreshMailState()
{
    if (m_scanning)
        return;

    m_scanning = true;
    m_stateDirty = false;
    m_prober->requestScan();
}

void MailController::onScanComplete(const MailSnapshot &snapshot)
{
    m_scanning = false;

    // 显隐跟随服务在线状态：邮箱进程未启动时卡片整体隐藏（产品约定），
    // 进程启动后由 serviceAppeared/扫描结果触发恢复。
    setServiceOnline(snapshot.serviceOnline);

    // 邮箱服务离线（主窗口未打开）：保留最近一次本地缓存摘要，
    // 不清空卡片内容；从未成功配置过时才落到未配置占位态。
    if (!snapshot.serviceOnline && m_mailConfigured) {
        if (m_stateDirty)
            m_debounceTimer->start();
        return;
    }

    const bool changed = (m_mailConfigured != snapshot.configured
        || m_unreadCount != snapshot.unreadCount
        || m_unreadCountValid != snapshot.unreadCountValid
        || m_latestSubject != snapshot.latestSubject
        || m_latestSender != snapshot.latestSender
        || m_clientName != snapshot.clientName
        || m_primaryAccount != snapshot.primaryAccount);

    if (changed) {
        m_mailConfigured = snapshot.configured;
        m_unreadCount = snapshot.unreadCount;
        m_unreadCountValid = snapshot.unreadCountValid;
        m_latestSubject = snapshot.latestSubject;
        m_latestSender = snapshot.latestSender;
        m_clientName = snapshot.clientName;
        m_primaryAccount = snapshot.primaryAccount;
        emit mailStateChanged();
    }

    if (m_stateDirty)
        m_debounceTimer->start();
}

void MailController::openMailClient()
{
    launchMailClient();
}

void MailController::launchMailClient()
{
    // 经 dde-am 统一拉起邮件主进程，与 dock 任务栏各插件的启动方式一致：
    // dde-am 是 ApplicationManager1 的客户端封装，在 Wayland(treeland) 下
    // 统一处理 xdg-activation，保证新窗口能正确激活抢焦点。
    const QStringList args = {
        QStringLiteral("--by-user"),
        QStringLiteral("--launch-type"), QStringLiteral("dde-tray-loader"),
        QStringLiteral("deepin-mail"),
    };

    if (m_launcher ? m_launcher(args)
                   : QProcess::startDetached(QStringLiteral("dde-am"), args))
        return;

    qCWarning(logDdeMail) << "Failed to launch deepin-mail via dde-am";
}
