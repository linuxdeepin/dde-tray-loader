// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

// MailPlugin 单元测试: 通过 PluginProxyInterface 假代理验证插件的
// 标识/标志位、dock 条目生命周期（显隐跟随邮箱服务在线状态）、排序键、
// 右键菜单 JSON、菜单动作触发与卡片窗口缓存; openMailClient 的 DBus
// 路径由假 AM1 服务承接。

#include "dsputils.h"

#include "mailplugin.h"

#include "constants.h"

#include <QWidget>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuickView>
#include <QWindow>

namespace {

class FakeProxyInter : public PluginProxyInterface
{
public:
    QList<QPair<PluginsItemInterface *, QString>> added;
    QList<QPair<PluginsItemInterface *, QString>> removed;
    QMap<QString, QVariant> values;
    int updateCalls = 0;
    int autoHideCalls = 0;
    int refreshCalls = 0;
    int appletCalls = 0;

    static QString storageKey(PluginsItemInterface *item, const QString &key)
    {
        return item->pluginName() + QLatin1Char('/') + key;
    }

    void itemAdded(PluginsItemInterface *const itemInter, const QString &itemKey) override
    {
        added.append({ itemInter, itemKey });
    }

    void itemUpdate(PluginsItemInterface *const itemInter, const QString &itemKey) override
    {
        Q_UNUSED(itemInter)
        Q_UNUSED(itemKey)
        ++updateCalls;
    }

    void itemRemoved(PluginsItemInterface *const itemInter, const QString &itemKey) override
    {
        removed.append({ itemInter, itemKey });
    }

    void requestWindowAutoHide(PluginsItemInterface *const itemInter, const QString &itemKey, const bool autoHide) override
    {
        Q_UNUSED(itemInter)
        Q_UNUSED(itemKey)
        Q_UNUSED(autoHide)
        ++autoHideCalls;
    }

    void requestRefreshWindowVisible(PluginsItemInterface *const itemInter, const QString &itemKey) override
    {
        Q_UNUSED(itemInter)
        Q_UNUSED(itemKey)
        ++refreshCalls;
    }

    void requestSetAppletVisible(PluginsItemInterface *const itemInter, const QString &itemKey, const bool show) override
    {
        Q_UNUSED(itemInter)
        Q_UNUSED(itemKey)
        Q_UNUSED(show)
        ++appletCalls;
    }

    void saveValue(PluginsItemInterface *const itemInter, const QString &key, const QVariant &value) override
    {
        values.insert(storageKey(itemInter, key), value);
    }

    const QVariant getValue(PluginsItemInterface *const itemInter, const QString &key, const QVariant &fallback = QVariant()) override
    {
        return values.value(storageKey(itemInter, key), fallback);
    }

    void removeValue(PluginsItemInterface *const itemInter, const QStringList &keyList) override
    {
        const QString prefix = itemInter->pluginName() + QLatin1Char('/');
        if (keyList.isEmpty()) {
            values.remove(storageKey(itemInter, QString()));
            const QStringList keys = values.keys();
            for (const QString &key : keys) {
                if (key.startsWith(prefix))
                    values.remove(key);
            }
            return;
        }
        for (const QString &key : keyList)
            values.remove(storageKey(itemInter, key));
    }
};

}   // namespace

class MailPluginTest : public DspTest
{
protected:
    FakeProxyInter m_proxy;
};

TEST_F(MailPluginTest, pluginIdentity)
{
    MailPlugin plugin;

    EXPECT_EQ(plugin.pluginName(), QStringLiteral("deepin-mail"));
    EXPECT_EQ(plugin.pluginDisplayName(), QStringLiteral("Mail"));
    EXPECT_EQ(plugin.cardItemKey(), QStringLiteral("deepin-mail-card"));
}

TEST_F(MailPluginTest, flagsDeclareCardOnly)
{
    MailPlugin plugin;

    // 纯卡片插件：不暴露为快捷面板项，也不暴露为托盘项
    const Dock::PluginFlags flags = plugin.flags();
    EXPECT_TRUE(flags & Dock::Attribute_HasCard);
    EXPECT_FALSE(flags & Dock::Type_Quick);
    EXPECT_FALSE(flags & Dock::Quick_Panel_Full);
    EXPECT_FALSE(flags & Dock::Type_Tray);
}

TEST_F(MailPluginTest, initAddsDockItem)
{
    // 邮箱进程在运行（服务在线）: init 后条目被添加。
    // 初始扫描是异步的（NameHasOwner → GetAccounts → GetUnread），
    // itemAdded 由 scanComplete 置 online 后触发，需等待。
    installMailService(MailServiceFull);
    mailData()->accountsJson = QStringLiteral("{\"accounts\":[{\"id\":\"a1\"}]}");

    MailPlugin plugin;
    plugin.init(&m_proxy);

    ASSERT_TRUE(waitFor([&] { return m_proxy.added.size() == 1; }));
    EXPECT_EQ(m_proxy.added.first().first, &plugin);
    EXPECT_EQ(m_proxy.added.first().second, QStringLiteral("deepin-mail"));
}

TEST_F(MailPluginTest, itemWidgetAlwaysNull)
{
    MailPlugin plugin;
    plugin.init(&m_proxy);

    // 纯卡片插件不提供任何停靠/托盘/快捷面板控件，
    // 卡片 surface 由加载器经 cardWindow() 直接创建。
    EXPECT_EQ(plugin.itemWidget(Dock::QUICK_ITEM_KEY), nullptr);
    EXPECT_EQ(plugin.itemWidget(QStringLiteral("deepin-mail")), nullptr);
    EXPECT_EQ(plugin.itemWidget(QStringLiteral("anything-else")), nullptr);
}

TEST_F(MailPluginTest, pluginStateSwitchedTogglesItem)
{
    installMailService(MailServiceFull);
    MailPlugin plugin;
    plugin.init(&m_proxy);
    ASSERT_TRUE(waitFor([&] { return m_proxy.added.size() == 1; }));
    EXPECT_FALSE(plugin.pluginIsDisable());   // 默认启用

    const int removedBefore = m_proxy.removed.size();
    plugin.pluginStateSwitched();   // → 禁用（同步触发 itemRemoved）
    EXPECT_TRUE(plugin.pluginIsDisable());
    EXPECT_EQ(m_proxy.values.value(QStringLiteral("deepin-mail/enable")).toBool(), false);
    ASSERT_EQ(m_proxy.removed.size(), removedBefore + 1);
    EXPECT_EQ(m_proxy.removed.last().second, QStringLiteral("deepin-mail"));

    plugin.pluginStateSwitched();   // → 重新启用（同步触发 itemAdded）
    EXPECT_FALSE(plugin.pluginIsDisable());
    ASSERT_EQ(m_proxy.added.size(), 2);
}

TEST_F(MailPluginTest, initHidesItemUntilMailServiceAppears)
{
    // 邮箱进程未启动（服务离线）: 条目不添加，卡片不常驻展示缓存摘要。
    MailPlugin plugin;
    plugin.init(&m_proxy);
    pumpEvents(200);
    EXPECT_TRUE(m_proxy.added.isEmpty());

    // 进程启动（服务注册）: serviceAppeared 置 online，条目恢复添加。
    installMailService(MailServiceFull);
    ASSERT_TRUE(waitFor([&] { return m_proxy.added.size() == 1; }));

    // 进程退出（服务注销）: 条目随之移除。
    const int removedBefore = m_proxy.removed.size();
    releaseMailService();
    ASSERT_TRUE(waitFor([&] { return m_proxy.removed.size() == removedBefore + 1; }));
    EXPECT_EQ(m_proxy.added.size(), 1);   // 不会重复添加
}

TEST_F(MailPluginTest, sortKeyRoundtrip)
{
    MailPlugin plugin;
    plugin.init(&m_proxy);

    EXPECT_EQ(plugin.itemSortKey(QStringLiteral("deepin-mail")), -1);   // 默认

    plugin.setSortKey(QStringLiteral("deepin-mail"), 5);
    EXPECT_EQ(plugin.itemSortKey(QStringLiteral("deepin-mail")), 5);
    EXPECT_EQ(m_proxy.values.value(QStringLiteral("deepin-mail/pos_deepin-mail_1")).toInt(), 5);
}

TEST_F(MailPluginTest, itemContextMenuJson)
{
    MailPlugin plugin;

    const QJsonDocument doc = QJsonDocument::fromJson(
        plugin.itemContextMenu(QStringLiteral("deepin-mail")).toUtf8());
    ASSERT_TRUE(doc.isObject());

    const QJsonArray items = doc.object().value(QStringLiteral("items")).toArray();
    ASSERT_EQ(items.size(), 1);
    const QJsonObject open = items.at(0).toObject();
    EXPECT_EQ(open.value(QStringLiteral("itemId")).toString(), QStringLiteral("open"));
    // itemText 经 QCoreApplication::translate, 本机已安装旧版翻译时返回本地化文案,
    // 故仅验证非空而不硬编码英文原文
    EXPECT_FALSE(open.value(QStringLiteral("itemText")).toString().isEmpty());
    EXPECT_TRUE(open.value(QStringLiteral("isActive")).toBool());
}

TEST_F(MailPluginTest, invokedMenuItemOpenLaunchesMailClient)
{
    MailPlugin plugin;
    plugin.init(&m_proxy);

    // dde-am 启动链注入: 记录参数并成功返回
    QStringList captured;
    int delegateCalls = 0;
    plugin.setLauncher([&](const QStringList &args) {
        captured = args;
        ++delegateCalls;
        return true;
    });

    plugin.invokedMenuItem(QStringLiteral("deepin-mail"), QStringLiteral("open"), false);
    EXPECT_TRUE(waitFor([&] { return delegateCalls == 1; }));
    EXPECT_TRUE(captured.contains(QStringLiteral("deepin-mail")));

    // 未知菜单项不触发启动
    plugin.invokedMenuItem(QStringLiteral("deepin-mail"), QStringLiteral("unknown"), true);
    pumpEvents(200);
    EXPECT_EQ(delegateCalls, 1);
}

TEST_F(MailPluginTest, cardWindowStableAcrossCalls)
{
    MailPlugin plugin;
    plugin.init(&m_proxy);

    QWindow *first = plugin.cardWindow();
    QWindow *second = plugin.cardWindow();

    if (first) {
        // 成功创建后缓存复用
        EXPECT_EQ(first, second);
        EXPECT_NE(qobject_cast<QQuickView *>(first), nullptr);
    } else {
        // 测试环境无 dtk QML 模块时 QML 加载失败, 稳定返回空
        EXPECT_EQ(second, nullptr);
    }
}

TEST_F(MailPluginTest, refreshIconIsNoop)
{
    MailPlugin plugin;
    plugin.init(&m_proxy);

    EXPECT_NO_FATAL_FAILURE(plugin.refreshIcon(QStringLiteral("deepin-mail")));
}
