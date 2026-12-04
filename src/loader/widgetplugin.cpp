// SPDX-FileCopyrightText: 2023 - 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "constants.h"
#include "plugin.h"
#include "widgetplugin.h"
#include "quickpluginitem.h"
#include "environments.h"

#include <QMenu>
#include <QPainter>
#include <QProcess>
#include <QVBoxLayout>
#include <QMouseEvent>
#include <QToolTip>

#include <DGuiApplicationHelper>

DGUI_USE_NAMESPACE

const QString DCCIconPath = CMAKE_INSTALL_PREFIX + QString("/share/dde-dock/icons/dcc-setting/");
const static int DockItemMargins = 0;

namespace {
class Q_DECL_HIDDEN EventFilter : public QObject
{
public:
    explicit EventFilter(QObject *parent)
        : QObject(parent)
    {
    }

public:
    bool eventFilter(QObject *watched, QEvent *event)
    {
        if (event->type() == QEvent::ToolTip) {
            const auto pos = static_cast<QHelpEvent*>(event)->globalPos();
            QMetaObject::invokeMethod(this, [this, pos] () {
                updateToolTipPosition(pos);
            }, Qt::QueuedConnection);
        } else if (event->type() == QEvent::CursorChange) {
            auto widget = qobject_cast<QWidget*>(watched);
            if (widget) {
                handleCursorChange(widget);
            }
        }
        return false;
    }
private:
    void updateToolTipPosition(const QPoint &pos)
    {
        const auto allWindows = qGuiApp->allWindows();
        const auto iter = std::find_if(allWindows.begin(), allWindows.end(), [] (QWindow *window) {
            return window->objectName() == "qtooltip_labelWindow";
        });

        if (iter == allWindows.end())
            return;

        const auto toolTipWindow = *iter;
        if (auto pluginPopup = Plugin::PluginPopup::getWithoutCreating(toolTipWindow)) {
            auto parentWindow = toolTipWindow->transientParent();
            if (parentWindow) {
                // 通过EmbedPlugin获取正确的插件位置
                if (auto plugin = Plugin::EmbedPlugin::getWithoutCreating(parentWindow)) {
                    auto pluginPos = plugin->pluginPos();
                    pluginPopup->setX(pluginPos.x() + pos.x());
                    pluginPopup->setY(pluginPos.y() + pos.y());
                } 
            }
        }
    }

    void handleCursorChange(QWidget *widget)
    {
        if (!widget || !widget->window() || !widget->window()->windowHandle())
            return;

        auto windowHandle = widget->window()->windowHandle();
        if (auto pluginPopup = Plugin::PluginPopup::getWithoutCreating(windowHandle)) {
            Qt::CursorShape cursorShape = windowHandle->cursor().shape();
            Q_EMIT pluginPopup->requestSetCursor(static_cast<int>(cursorShape));
        }
    }
};
}

namespace dock {
WidgetPlugin::WidgetPlugin(PluginsItemInterface* pluginsItemInterface, QObject *parent)
    : QObject(parent)
    , m_pluginsItemInterface(pluginsItemInterface)
{
    QMetaObject::invokeMethod(this, [this](){
        m_pluginsItemInterface->init(this);
    });

    auto pluginsItemInterfaceV2 = dynamic_cast<PluginsItemInterfaceV2 *>(pluginsItemInterface);
    if (pluginsItemInterfaceV2) {
        pluginsItemInterfaceV2->setMessageCallback(WidgetPlugin::messageCallback);
    }

    // transparent background for tooltip.
    auto pt = QToolTip::palette();
    pt.setBrush(QPalette::Window, Qt::transparent);
    QToolTip::setPalette(pt);

    qApp->installEventFilter(new EventFilter(this));
}

WidgetPlugin::~WidgetPlugin()
{
}

void WidgetPlugin::itemAdded(PluginsItemInterface * const itemInter, const QString &itemKey)
{
    qDebug() << "itemAdded:" << itemKey;

    m_itemAdded = true;
    auto flag = getPluginFlags();
    const bool hasCarrier = flag & (Dock::Type_Quick | Dock::Type_System
                                    | Dock::Type_Tray | Dock::Type_Tool);
    if (flag & Dock::Attribute_HasCard) {
        if (hasCarrier) {
            // 有载体（quick/tray 等）的插件维持原状：卡片区只在时尚模式下存在，
            // 未开启时不创建卡片 surface，免得白占一套 QtQuick 的渲染资源；
            // 载体 surface 收到 MSG_DOCK_FASHION_MODE 后再按需创建。
            if (m_fashionMode) {
                createCardItemIfNeeded(itemInter);
            }
        } else {
            // 纯卡片插件（如 mail）：没有任何能收 dock 广播的载体 surface，
            // 若等广播再建卡，则永远建不起来（死锁）。dock 对任何
            // create_plugin 应答都会下发 MSG_DOCK_FASHION_MODE，因此卡片
            // surface 一律先建：既拿到初始 fashion 状态，又是后续广播的
            // 通路（bindCardPluginSurface 会连接 eventMessage）。非时尚
            // 模式下 dock 侧没有卡片区，该 surface 不会被展示；时尚模式
            // 下若此时隐藏它，surface 随之销毁、切回时收不到广播，因此
            // 保持保活不隐藏。
            createCardItemIfNeeded(itemInter);
        }
    }

    if (flag & Dock::Type_Quick) {
        if (!Plugin::EmbedPlugin::contains(itemInter->pluginName(), Plugin::EmbedPlugin::Quick)) {
            PluginItem *item = new QuickPluginItem(itemInter, itemKey);
            item->init();
            item->setPluginFlags(flag);
            Plugin::EmbedPlugin* plugin = Plugin::EmbedPlugin::get(item->windowHandle());
            initConnections(plugin, item);
            plugin->setPluginFlags(flag);
            plugin->setPluginId(itemInter->pluginName());
            plugin->setDisplayName(itemInter->pluginDisplayName());
            plugin->setItemKey(Dock::QUICK_ITEM_KEY);
            plugin->setPluginType(Plugin::EmbedPlugin::Quick);
            plugin->setPluginSizePolicy(itemInter->pluginSizePolicy());
            item->windowHandle()->hide();
            item->show();
        } else {
            auto quickItem = m_pluginsItemInterface->itemWidget(Dock::QUICK_ITEM_KEY);
            if(quickItem) {
                quickItem->window()->windowHandle()->show();
            }
        }
    }
    if (flag & Dock::Type_Quick || flag & Dock::Type_System
        || flag & Dock::Type_Tray) {
        if (PluginItem::isForceUndock(flag)) {
            return;
        }

        if (!Plugin::EmbedPlugin::contains(itemInter->pluginName(), Plugin::EmbedPlugin::Tray, itemKey) && m_pluginsItemInterface->itemWidget(itemKey)) {
            PluginItem *item = new PluginItem(itemInter, itemKey);
            item->init();
            item->updatePluginContentMargin(DockItemMargins);
            item->setPluginFlags(flag);
            Plugin::EmbedPlugin* plugin = Plugin::EmbedPlugin::get(item->windowHandle());
            initConnections(plugin, item);
            plugin->setPluginFlags(flag);
            plugin->setPluginId(itemInter->pluginName());
            plugin->setDisplayName(itemInter->pluginDisplayName());
            plugin->setItemKey(itemKey);
            plugin->setPluginType(Plugin::EmbedPlugin::Tray);
            plugin->setPluginSizePolicy(itemInter->pluginSizePolicy());
            if (flag & Dock::Attribute_CanSetting) {
                const QString path = DCCIconPath + itemInter->pluginName() + ".svg";
                plugin->setDccIcon(path);
            }
            item->windowHandle()->hide();
            item->show();
        } else {
            auto trayItem = m_pluginsItemInterface->itemWidget(itemKey);
            if (trayItem) {
                trayItem->window()->windowHandle()->show();
            }
        }
    }
    if (flag & Dock::Type_Tool) {
        if (!Plugin::EmbedPlugin::contains(itemInter->pluginName(), Plugin::EmbedPlugin::Fixed, itemKey)) {
            PluginItem *item = new PluginItem(itemInter, itemKey);
            item->init();
            item->updatePluginContentMargin(DockItemMargins);
            item->setPluginFlags(flag);
            Plugin::EmbedPlugin* plugin = Plugin::EmbedPlugin::get(item->windowHandle());
            initConnections(plugin, item);
            plugin->setPluginFlags(flag);
            plugin->setDisplayName(itemInter->pluginDisplayName());
            plugin->setPluginId(itemInter->pluginName());
            plugin->setItemKey(itemKey);
            plugin->setPluginType(Plugin::EmbedPlugin::Fixed);
            plugin->setPluginSizePolicy(itemInter->pluginSizePolicy());
            if (flag & Dock::Attribute_CanSetting) {
                const QString path = DCCIconPath + itemInter->pluginName() + ".svg";
                plugin->setDccIcon(path);
            }
            item->windowHandle()->hide();
            item->show();
        }
    }
}

void WidgetPlugin::itemUpdate(PluginsItemInterface * const itemInter, const QString &itemKey)
{
    Q_UNUSED(itemInter)
    if(m_pluginItem) m_pluginItem->update();

    auto widget = m_pluginsItemInterface->itemWidget(itemKey);
    if (widget) widget->update();

    auto quickPanel = m_pluginsItemInterface->itemWidget(Dock::QUICK_ITEM_KEY);
    if(quickPanel) quickPanel->update();

    auto popupWidget = m_pluginsItemInterface->itemPopupApplet(itemKey);
    if (popupWidget) popupWidget->update();

    auto tipsWidget = m_pluginsItemInterface->itemTipsWidget(itemKey);
    if (tipsWidget) tipsWidget->update();

}

void WidgetPlugin::itemRemoved(PluginsItemInterface * const itemInter, const QString &itemKey)
{
    Q_UNUSED(itemInter)

    m_itemAdded = false;
    if (m_cardItem) {
        m_cardItem->hide();
    }

    auto widget = m_pluginsItemInterface->itemWidget(itemKey);
    if(widget && widget->window() && widget->window()->windowHandle()) {
        widget->window()->windowHandle()->hide();
    }

    auto quickPanel = m_pluginsItemInterface->itemWidget(Dock::QUICK_ITEM_KEY);
    if(quickPanel && quickPanel->window() && quickPanel->window()->windowHandle()) {
        quickPanel->window()->windowHandle()->hide();
    }

    auto popupWidget = m_pluginsItemInterface->itemPopupApplet(itemKey);
    if(popupWidget && popupWidget->windowHandle()) popupWidget->windowHandle()->hide();

    auto tipsWidget = m_pluginsItemInterface->itemTipsWidget(itemKey);
    if(tipsWidget && tipsWidget->windowHandle()) tipsWidget->windowHandle()->hide();
}

void WidgetPlugin::requestWindowAutoHide(PluginsItemInterface * const itemInter, const QString &itemKey, const bool autoHide)
{
    Q_UNUSED(itemInter)
    Q_UNUSED(itemKey)
    Q_UNUSED(autoHide)
}

void WidgetPlugin::requestRefreshWindowVisible(PluginsItemInterface * const itemInter, const QString &itemKey)
{
    Q_UNUSED(itemInter)
    Q_UNUSED(itemKey)
}

void WidgetPlugin::requestSetAppletVisible(PluginsItemInterface * const itemInter, const QString &itemKey, const bool visible)
{
    QWidget* appletWidget = itemInter->itemPopupApplet(itemKey);

    if (!visible) {
        if (appletWidget == nullptr || !appletWidget->isVisible()) {
            auto widget = itemInter->itemWidget(itemKey);
            if (widget && widget->window()) {
                Plugin::EmbedPlugin *plugin = Plugin::EmbedPlugin::get(widget->window()->windowHandle());
                if (plugin) {
                    qDebug() << "send hide quick panel message";
                    emit plugin->closeQuickPanel();
                } else {
                    qWarning() << "plugin is null";
                }
            } else {
                qWarning() << "item window is null";
            }
        }
    } else {
        if (!appletWidget) {
            qWarning() << itemKey << " plugin applet popup is null";
            return;
        }

        trackAppletWidget(appletWidget);

        updateDockContainerState(itemInter, false);
        if (Plugin::PluginPopup::contains(appletWidget->windowHandle())) {
            Plugin::PluginPopup::remove(appletWidget->windowHandle());
        }

        appletWidget->winId();
        appletWidget->setParent(nullptr);
        appletWidget->setAttribute(Qt::WA_TranslucentBackground);

        bool hasCreated = Plugin::PluginPopup::contains(appletWidget->windowHandle());
        auto pluginPopup = Plugin::PluginPopup::get(appletWidget->windowHandle());
        if (!hasCreated) {
            connect(pluginPopup, &Plugin::PluginPopup::eventGeometry, appletWidget, [appletWidget](const QRect &geometry) {
                appletWidget->setFixedSize(geometry.size());
                appletWidget->update();
            });
        }

        pluginPopup->setPluginId(m_pluginsItemInterface->pluginName());
        pluginPopup->setItemKey(itemKey);
        pluginPopup->setPopupType(Plugin::PluginPopup::PopupTypeEmbed);
        appletWidget->show();
        appletWidget->setFocus();
    }
}

void WidgetPlugin::saveValue(PluginsItemInterface * const itemInter, const QString &key, const QVariant &value)
{
    Q_UNUSED(itemInter)
    Q_UNUSED(key)
    Q_UNUSED(value)
}

const QVariant WidgetPlugin::getValue(PluginsItemInterface *const itemInter, const QString &key, const QVariant& fallback)
{
    Q_UNUSED(itemInter)
    Q_UNUSED(key)
    return fallback;
}

void WidgetPlugin::removeValue(PluginsItemInterface *const itemInter, const QStringList &keyList)
{
    Q_UNUSED(itemInter)
    Q_UNUSED(keyList)
}

void WidgetPlugin::updateDockContainerState(PluginsItemInterface *itemInter, bool onDock)
{
    auto iter = dynamic_cast<PluginsItemInterfaceV2 *>(itemInter);
    if (!iter)
        return;

    QJsonObject obj;
    obj[Dock::MSG_TYPE] = Dock::MSG_APPLET_CONTAINER;
    obj[Dock::MSG_DATA] = onDock ? Dock::APPLET_CONTAINER_DOCK
                                 : Dock::APPLET_CONTAINER_QUICK_PANEL;

    QJsonDocument msg;
    msg.setObject(obj);

    iter->message(msg.toJson());
}

void WidgetPlugin::onDockColorThemeChanged(uint32_t type)
{
    qDebug() << "onDockColorThemeChanged:" << type;
    DGuiApplicationHelper::instance()->setPaletteType(static_cast<DGuiApplicationHelper::ColorType>(type));
}

void WidgetPlugin::onDockPositionChanged(uint32_t position)
{
    qApp->setProperty(PROP_POSITION, position);
    m_pluginsItemInterface->positionChanged(static_cast<Dock::Position>(position));
}

void WidgetPlugin::onDockDisplayModeChanged(uint32_t displayMode)
{
    qApp->setProperty(PROP_DISPLAY_MODE, displayMode);
    m_pluginsItemInterface->displayModeChanged(static_cast<Dock::DisplayMode>(displayMode));
}

void WidgetPlugin::onDockEventMessageArrived(const QString &message)
{
    const QJsonObject msgObj = QJsonDocument::fromJson(message.toUtf8()).object();
    if (msgObj.value(Dock::MSG_TYPE).toString() == Dock::MSG_DOCK_FASHION_MODE) {
        setFashionMode(msgObj.value(Dock::MSG_DATA).toBool());
    }

    auto pluginsItemInterfaceV2 = dynamic_cast<PluginsItemInterfaceV2 *>(m_pluginsItemInterface);
    if (!pluginsItemInterfaceV2)
        return;

    if (getRootObj(message).value(Dock::MSG_TYPE).toString() == Dock::MSG_SET_APPLET_MIN_HEIGHT) {
        if (m_appletWidget && m_appletWidget->isVisible()) {
            m_pendingAppletMinHeightMsg = message;
            return;
        }
        m_pendingAppletMinHeightMsg.clear();
    }

    pluginsItemInterfaceV2->message(message);
}

void WidgetPlugin::trackAppletWidget(QWidget *applet)
{
    if (!applet || m_appletWidget == applet)
        return;

    if (m_appletWidget)
        m_appletWidget->removeEventFilter(this);

    m_appletWidget = applet;
    m_appletWidget->installEventFilter(this);
}

void WidgetPlugin::flushPendingAppletMinHeight()
{
    if (m_pendingAppletMinHeightMsg.isEmpty())
        return;

    const QString message = m_pendingAppletMinHeightMsg;
    m_pendingAppletMinHeightMsg.clear();

    if (auto pluginsItemInterfaceV2 = dynamic_cast<PluginsItemInterfaceV2 *>(m_pluginsItemInterface))
        pluginsItemInterfaceV2->message(message);
}

bool WidgetPlugin::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_appletWidget && event->type() == QEvent::Show)
        flushPendingAppletMinHeight();

    return QObject::eventFilter(watched, event);
}

void WidgetPlugin::setFashionMode(bool fashionMode)
{
    if (m_fashionMode == fashionMode) {
        return;
    }

    m_fashionMode = fashionMode;

    if (!(getPluginFlags() & Dock::Attribute_HasCard)) {
        return;
    }

    // 退出时尚模式时把卡片收起来，任务栏侧的 surface 随之销毁；
    // 重新进入时 createCardItemIfNeeded() 会重建绑定再显示。
    // 纯卡片插件例外：它没有其他可收广播的载体，卡片 surface 是唯一的
    // 消息通路，隐藏会导致 fashion 切回时收不到广播（死锁），因此保活。
    if (!m_fashionMode) {
        if ((getPluginFlags() & (Dock::Type_Quick | Dock::Type_System
                                 | Dock::Type_Tray | Dock::Type_Tool))
            && m_cardItem) {
            m_cardItem->hide();
        }
        return;
    }

    // 插件项还没添加（例如音乐插件此时没有播放器）时不建卡片，
    // 等 itemAdded() 时再按当前模式创建。
    if (m_itemAdded) {
        createCardItemIfNeeded(m_pluginsItemInterface);
    }
}

Plugin::EmbedPlugin* WidgetPlugin::getPlugin(QWidget* widget)
{
    widget->setParent(nullptr);
    widget->winId();
    return Plugin::EmbedPlugin::get(widget->windowHandle());
}

void WidgetPlugin::createCardItemIfNeeded(PluginsItemInterface *itemInter)
{
    auto cardInterface = dynamic_cast<PluginsItemInterfaceV3 *>(itemInter);
    if (!cardInterface) {
        return;
    }

    // The plugin may drop its card window while the item is removed, recreate it in that case.
    if (m_cardItem && !m_cardItem->window()) {
        delete m_cardItem;
        m_cardItem = nullptr;
    }

    if (!m_cardItem) {
        const QString itemKey = cardInterface->cardItemKey();
        if (itemKey.isEmpty()) {
            return;
        }

        auto cardItem = new CardPluginItem(cardInterface, itemKey, this);
        if (!cardItem->init() || !cardItem->window()) {
            cardItem->deleteLater();
            qWarning() << "create card plugin surface failed" << itemInter->pluginName() << itemKey;
            return;
        }

        m_cardItem = cardItem;
    }

    // The EmbedPlugin binding is dropped whenever the card window gets hidden, so it has to be
    // rebuilt before showing again, otherwise the compositor refuses to create a plugin surface
    // for this window and the card never shows up anymore.
    if (!bindCardPluginSurface(itemInter)) {
        return;
    }

    m_cardItem->show();
}

bool WidgetPlugin::bindCardPluginSurface(PluginsItemInterface *itemInter)
{
    auto cardInterface = dynamic_cast<PluginsItemInterfaceV3 *>(itemInter);
    if (!cardInterface) {
        return false;
    }

    if (!m_cardItem || !m_cardItem->window()) {
        return false;
    }

    auto window = m_cardItem->window();
    const bool bound = Plugin::EmbedPlugin::contains(window);
    auto plugin = Plugin::EmbedPlugin::get(window);
    if (!plugin) {
        qWarning() << "Failed to get EmbedPlugin for card window" << itemInter->pluginName() << m_cardItem->itemKey();
        return false;
    }

    plugin->setPluginFlags(getPluginFlags());
    plugin->setPluginId(itemInter->pluginName());
    plugin->setDisplayName(itemInter->pluginDisplayName());
    plugin->setItemKey(m_cardItem->itemKey());
    plugin->setPluginType(Plugin::EmbedPlugin::Card);
    plugin->setPluginSizePolicy(itemInter->pluginSizePolicy());

    if (bound) {
        return true;
    }

    connect(plugin, &Plugin::EmbedPlugin::dockColorThemeChanged, this, &WidgetPlugin::onDockColorThemeChanged, Qt::UniqueConnection);
    // 纯卡片插件没有其他载体，卡片 surface 就是唯一的 dock 消息通路：
    // fashion 切换广播、panel size 等事件都经它到达 WidgetPlugin。
    connect(plugin, &Plugin::EmbedPlugin::eventMessage, this, &WidgetPlugin::onDockEventMessageArrived, Qt::UniqueConnection);
    connect(plugin, &Plugin::EmbedPlugin::eventGeometry, m_cardItem, [this](const QRect &geometry) {
        if (m_cardItem) {
            m_cardItem->resize(geometry.size());
        }
    });

    // The order has to travel as a message: it is only known after the plugin is
    // loaded, while create_plugin() has already been sent by then.  Queue it so
    // the plugin surface exists on the dock side before the message arrives.
    const int order = cardInterface->cardOrder();
    QMetaObject::invokeMethod(plugin, [plugin, order] {
        Q_EMIT plugin->requestMessage(cardOrderMessage(order));
    }, Qt::QueuedConnection);

    return true;
}

void WidgetPlugin::initConnections(Plugin::EmbedPlugin *plugin, PluginItem *pluginItem)
{
    if (!plugin)
        return;

    connect(plugin, &Plugin::EmbedPlugin::dockColorThemeChanged, this, &WidgetPlugin::onDockColorThemeChanged, Qt::UniqueConnection);
    connect(plugin, &Plugin::EmbedPlugin::dockPositionChanged, this, &WidgetPlugin::onDockPositionChanged, Qt::UniqueConnection);
    connect(plugin, &Plugin::EmbedPlugin::eventMessage, this, &WidgetPlugin::onDockEventMessageArrived, Qt::UniqueConnection);
    connect(pluginItem, &PluginItem::appletOpened, this, &WidgetPlugin::trackAppletWidget, Qt::UniqueConnection);

    connect(plugin, &Plugin::EmbedPlugin::eventGeometry, this, [this, plugin, pluginItem](const QRect &geometry) {
        if (plugin->pluginType() == Plugin::EmbedPlugin::Quick) {
            pluginItem->updateItemWidgetSize(geometry.size());
        } else {
            if (geometry.width() == -1 || geometry.height() == -1) {
                if (geometry.width() < 0 && geometry.height() < 0) return;
                QSize size = geometry.width() == -1 ? QSize(geometry.height(), geometry.height()) : QSize(geometry.width(), geometry.width());
                pluginUpdateDockSize(size);
            }
        }
    });

    connect(plugin, &Plugin::EmbedPlugin::contentMarginChanged, pluginItem, &PluginItem::updatePluginContentMargin);
    connect(plugin, &Plugin::EmbedPlugin::dockPositionChanged, pluginItem, [pluginItem] {
        pluginItem->updatePluginContentMargin(pluginItem->getSpacing());
    });

    connect(pluginItem, &PluginItem::recvMouseEvent, plugin, &Plugin::EmbedPlugin::pluginRecvMouseEvent);
    connect(pluginItem, &PluginItem::sigRequestShutdown, plugin, &Plugin::EmbedPlugin::pluginRequestShutdown);
}

int WidgetPlugin::getPluginFlags()
{
    Dock::PluginFlags flags = Dock::PluginFlag::Type_Tray | Dock::PluginFlag::Attribute_Normal;

    auto pluginsItemInterfaceV2 = dynamic_cast<PluginsItemInterfaceV2 *>(m_pluginsItemInterface);
    if (pluginsItemInterfaceV2) {
        flags = pluginsItemInterfaceV2->flags();
        if (pluginsItemInterfaceV2->pluginName() == "grand-search") {
            flags |= (Dock::PluginFlag)Attribute_ForceUnDock;
        }
    } else {
        bool ok;
        auto object = dynamic_cast<QObject*>(m_pluginsItemInterface);
        if (object)
            flags = (Dock::PluginFlag)object->property("pluginFlags").toInt(&ok);
        if (!ok) {
            qWarning() << "failed to pluginFlags toInt!";
        }
    }

    return flags;
}

QString WidgetPlugin::messageCallback(PluginsItemInterfaceV2 *pluginItem, const QString &msg)
{
    qInfo() << "Plugin callback message:" << pluginItem->pluginName() << msg;

    QJsonObject ret;
    ret["code"] = -1;

    auto rootObj = getRootObj(msg);
    if (rootObj.isEmpty()) {
        qWarning() << "Root object is empty";
        return toJson(ret);
    }

    auto msgType = rootObj.value(Dock::MSG_TYPE);
    if (msgType == Dock::MSG_SUPPORT_FLAG_CHANGED) {
        bool changed = supportFlag(pluginItem);
        foreach (auto plugin, Plugin::EmbedPlugin::all()) {
            Q_EMIT plugin->pluginSupportFlagChanged(changed);
        }
    } else {
        foreach (auto plugin, Plugin::EmbedPlugin::all()) {
            if (plugin->pluginId() == pluginItem->pluginName()) {
                Q_EMIT plugin->requestMessage(msg);
                break;
            }
        }
    }

    ret["code"] = 0;
    return toJson(ret);
}

QJsonObject WidgetPlugin::getRootObj(const QString &jsonStr)
{
    QJsonParseError jsonParseError;
    const QJsonDocument &resultDoc = QJsonDocument::fromJson(jsonStr.toLocal8Bit(), &jsonParseError);
    if (jsonParseError.error != QJsonParseError::NoError || resultDoc.isEmpty()) {
        qWarning() << "Result json parse error";
        return QJsonObject();
    }

    return resultDoc.object();
}

QString WidgetPlugin::toJson(const QJsonObject &jsonObj)
{
    QJsonDocument doc;
    doc.setObject(jsonObj);
    return doc.toJson();
}

bool WidgetPlugin::supportFlag(PluginsItemInterfaceV2 *pluginV2)
{
    if (!pluginV2) {
        return true;
    }

    QJsonObject obj;
    obj[Dock::MSG_TYPE] = Dock::MSG_GET_SUPPORT_FLAG;

    auto ret = pluginV2->message(toJson(obj));
    if (ret.isEmpty())
        return true;

    auto rootObj = getRootObj(ret);
    if (rootObj.isEmpty() || !rootObj.contains(Dock::MSG_SUPPORT_FLAG)) {
        return true;
    }

    return rootObj.value(Dock::MSG_SUPPORT_FLAG).toBool(true);
}

void WidgetPlugin::pluginUpdateDockSize(const QSize &size)
{
    auto pluginsItemInterfaceV2 = dynamic_cast<PluginsItemInterfaceV2 *>(m_pluginsItemInterface);
    if (!pluginsItemInterfaceV2) {
        return;
    }

    QJsonObject sizeData;
    sizeData["width"] = size.width();
    sizeData["height"] = size.height();

    QJsonObject obj;
    obj[Dock::MSG_TYPE] = Dock::MSG_DOCK_PANEL_SIZE_CHANGED;
    obj[Dock::MSG_DATA] = sizeData;

    QJsonDocument doc;
    doc.setObject(obj);

    pluginsItemInterfaceV2->message(doc.toJson());
}

QString WidgetPlugin::activeStateMessage(bool isActive)
{
    QJsonObject msg;
    msg[Dock::MSG_TYPE] = Dock::MSG_ITEM_ACTIVE_STATE;
    msg[Dock::MSG_DATA] = isActive;
    QJsonDocument doc;
    doc.setObject(msg);
    return doc.toJson();
}

QString WidgetPlugin::cardOrderMessage(int order)
{
    QJsonObject msg;
    msg[Dock::MSG_TYPE] = Dock::MSG_CARD_ORDER;
    msg[Dock::MSG_DATA] = order;
    QJsonDocument doc;
    doc.setObject(msg);
    return doc.toJson();
}

}
