// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "mailplugin.h"

#include "mailcontroller.h"
#include "maillog.h"

#include "constants.h"

#include <QQuickView>
#include <QQmlContext>
#include <QQmlEngine>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCoreApplication>

#define MAIL_KEY "deepin-mail"
#define STATE_KEY "enable"

// ── MailPlugin ──

MailPlugin::MailPlugin(QObject *parent)
    : QObject(parent)
{
}

MailPlugin::~MailPlugin()
{
    if (m_cardView) {
        delete m_cardView;
        m_cardView = nullptr;
    }
}

const QString MailPlugin::pluginName() const
{
    return QStringLiteral("deepin-mail");
}

const QString MailPlugin::pluginDisplayName() const
{
    return QCoreApplication::translate("Plugin.DisplayName", "Mail");
}

void MailPlugin::init(PluginProxyInterface *proxyInter)
{
    qCDebug(logDdeMail) << "Mail plugin initializing";
    m_proxyInter = proxyInter;

    // 翻译随 dde-dock 共享翻译管线加载（plugins/dde-dock/translations/
    // dde-dock_*.ts，由 src/loader/main.cpp 启动时统一 loadTranslator）。

    m_controller.reset(new MailController(this));

    // 卡片显隐跟随邮箱主进程：进程未启动时隐藏，启动后恢复显示
    connect(m_controller.data(), &MailController::mailServiceOnlineChanged,
            this, &MailPlugin::refreshPluginItemsVisible);

    refreshPluginItemsVisible();
}

QWidget *MailPlugin::itemWidget(const QString &itemKey)
{
    // 纯卡片插件：不提供任何停靠/托盘/快捷面板控件，卡片 surface 由加载器
    // 经 cardWindow() 直接创建，不经过 itemWidget。
    Q_UNUSED(itemKey)
    return nullptr;
}

Dock::PluginFlags MailPlugin::flags() const
{
    // 仅声明 Attribute_HasCard：不声明 Type_Quick/Type_Tray，避免在快捷
    // 面板暴露磁贴。卡片 surface 由加载器直接创建，其 create_plugin 应答
    // 携带 MSG_DOCK_FASHION_MODE，加载器据此决定卡片显隐（见加载器
    // WidgetPlugin::itemAdded 对纯卡片插件的处理）。
    return Dock::Attribute_HasCard;
}

bool MailPlugin::pluginIsDisable()
{
    return !m_proxyInter->getValue(this, STATE_KEY, true).toBool();
}

void MailPlugin::pluginStateSwitched()
{
    m_proxyInter->saveValue(this, STATE_KEY, pluginIsDisable());
    refreshPluginItemsVisible();
}

int MailPlugin::itemSortKey(const QString &itemKey)
{
    const QString key = QString("pos_%1_%2").arg(itemKey).arg(Dock::Efficient);
    return m_proxyInter->getValue(this, key, -1).toInt();
}

void MailPlugin::setSortKey(const QString &itemKey, const int order)
{
    const QString key = QString("pos_%1_%2").arg(itemKey).arg(Dock::Efficient);
    m_proxyInter->saveValue(this, key, order);
}

const QString MailPlugin::itemContextMenu(const QString &itemKey)
{
    Q_UNUSED(itemKey)

    QJsonObject menuObj;
    QJsonArray items;

    QJsonObject openItem;
    openItem["itemId"] = "open";
    openItem["itemText"] = QCoreApplication::translate("Plugin.OpenMail", "Open Mail");
    openItem["isActive"] = true;
    items.append(openItem);

    menuObj["items"] = items;
    return QJsonDocument(menuObj).toJson();
}

void MailPlugin::setLauncher(MailController::Launcher launcher)
{
    if (m_controller)
        m_controller->setLauncher(std::move(launcher));
}

void MailPlugin::invokedMenuItem(const QString &itemKey, const QString &menuId, const bool checked)
{
    Q_UNUSED(itemKey)
    Q_UNUSED(checked)

    if (menuId == QLatin1String("open")) {
        m_controller->openMailClient();
    }
}

void MailPlugin::refreshIcon(const QString &itemKey)
{
    Q_UNUSED(itemKey)
}

QString MailPlugin::cardItemKey() const
{
    return QStringLiteral("deepin-mail-card");
}

QWindow *MailPlugin::cardWindow() const
{
    if (m_cardView) {
        return m_cardView;
    }

    auto view = new QQuickView;
    view->setColor(Qt::transparent);
    view->setResizeMode(QQuickView::SizeRootObjectToView);
    view->rootContext()->setContextProperty(QStringLiteral("mailController"), m_controller.data());
    view->setSource(QUrl(QStringLiteral("qrc:/mail/MailCard.qml")));
    if (view->status() == QQuickView::Error) {
        delete view;
        return nullptr;
    }

    QQmlEngine::setObjectOwnership(view, QQmlEngine::CppOwnership);
    connect(this, &QObject::destroyed, view, [view] { delete view; });

    m_cardView = view;
    return m_cardView;
}

void MailPlugin::refreshPluginItemsVisible()
{
    if (!m_proxyInter) {
        return;
    }

    // 对齐 media 插件：邮箱进程未启动（org.deepin.mail 服务离线）时
    // 移除插件项，卡片随之隐藏；进程启动后重新添加。载体（quick surface）
    // 在 itemAdded 时重建，dock 会在 surface 重建时重新下发时尚模式消息。
    if (pluginIsDisable() || !m_controller || !m_controller->mailServiceOnline()) {
        m_proxyInter->itemRemoved(this, MAIL_KEY);
        return;
    }

    m_proxyInter->itemAdded(this, MAIL_KEY);
}

