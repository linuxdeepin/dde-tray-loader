// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "mailprober.h"
#include <QTimer>
#include <functional>

class MailController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool mailConfigured READ mailConfigured NOTIFY mailStateChanged FINAL)
    Q_PROPERTY(int unreadCount READ unreadCount NOTIFY mailStateChanged FINAL)
    Q_PROPERTY(bool unreadCountValid READ unreadCountValid NOTIFY mailStateChanged FINAL)
    Q_PROPERTY(QString unreadCountText READ unreadCountText NOTIFY mailStateChanged FINAL)
    Q_PROPERTY(QString latestSubject READ latestSubject NOTIFY mailStateChanged FINAL)
    Q_PROPERTY(QString latestSender READ latestSender NOTIFY mailStateChanged FINAL)
    Q_PROPERTY(QString clientName READ clientName NOTIFY mailStateChanged FINAL)
    Q_PROPERTY(QString primaryAccount READ primaryAccount NOTIFY mailStateChanged FINAL)
    // 邮箱主进程（org.deepin.mail 服务）是否在线；卡片显隐跟随此状态，
    // 对齐 media 插件 isWorking() 的设计
    Q_PROPERTY(bool mailServiceOnline READ mailServiceOnline NOTIFY mailServiceOnlineChanged FINAL)

public:
    explicit MailController(QObject *parent = nullptr);
    ~MailController() override;

    bool mailConfigured() const;
    int unreadCount() const;
    bool unreadCountValid() const;
    QString unreadCountText() const;
    QString latestSubject() const;
    QString latestSender() const;
    QString clientName() const;
    QString primaryAccount() const;
    bool mailServiceOnline() const;

    Q_INVOKABLE void openMailClient();

    // 启动链实现体：dde-am → AM1 DBus → StartServiceByName。公开供测试直接驱动。
    void launchMailClient();

    // 测试注入点：替换真实 dde-am 拉起（返回是否委托成功）
    using Launcher = std::function<bool(const QStringList &args)>;
    void setLauncher(Launcher launcher) { m_launcher = std::move(launcher); }

signals:
    void mailStateChanged();
    void mailServiceOnlineChanged();

private slots:
    void refreshMailState();
    void markStateDirty();
    void onScanComplete(const MailSnapshot &snapshot);
    void setServiceOnline(bool online);

private:
    MailProber *m_prober = nullptr;

    // 最近一次成功扫描的缓存。服务短暂离线或扫描失败时，卡片
    // 继续展示这份缓存摘要而不是清空（显隐由 mailServiceOnline 决定）。
    bool m_mailConfigured = false;
    int m_unreadCount = 0;
    bool m_unreadCountValid = true;
    QString m_latestSubject;
    QString m_latestSender;
    QString m_clientName;
    QString m_primaryAccount;

    bool m_stateDirty = true;
    bool m_scanning = false;
    bool m_serviceOnline = false;

    QTimer *m_debounceTimer = nullptr;
    QTimer *m_refreshTimer = nullptr;
    Launcher m_launcher;
};
