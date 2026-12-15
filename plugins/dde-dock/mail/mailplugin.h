// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef MAILPLUGIN_H
#define MAILPLUGIN_H

#include "pluginsiteminterface_v3.h"
#include "mailcontroller.h"

#include <QPointer>
#include <QScopedPointer>

class QLabel;
class QQuickView;

class MailPlugin : public QObject, public PluginsItemInterfaceV3
{
    Q_OBJECT
    Q_INTERFACES(PluginsItemInterfaceV3)
    Q_PLUGIN_METADATA(IID ModuleInterface_iid_V3 FILE "deepin-mail.json")

public:
    explicit MailPlugin(QObject *parent = nullptr);
    ~MailPlugin() override;

    // V1 required interfaces
    const QString pluginName() const override;
    const QString pluginDisplayName() const override;
    void init(PluginProxyInterface *proxyInter) override;
    QWidget *itemWidget(const QString &itemKey) override;

    // V2 interfaces
    Dock::PluginFlags flags() const override;
    bool pluginIsDisable() override;
    void pluginStateSwitched() override;
    int itemSortKey(const QString &itemKey) override;
    void setSortKey(const QString &itemKey, const int order) override;
    const QString itemContextMenu(const QString &itemKey) override;
    void invokedMenuItem(const QString &itemKey, const QString &menuId, const bool checked) override;
    void refreshIcon(const QString &itemKey) override;

    // V3
    QString cardItemKey() const override;
    QWindow *cardWindow() const override;

    // 测试注入：透传给内部 MailController（dde-am 拉起替换点）
    void setLauncher(MailController::Launcher launcher);

private:
    void refreshPluginItemsVisible();

    QScopedPointer<MailController> m_controller;
    mutable QPointer<QQuickView> m_cardView;
};

#endif // MAILPLUGIN_H
