// SPDX-FileCopyrightText: 2023-2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pluginmanagerintegration_p.h"
#include "constants.h"
#include "plugin.h"
#include "pluginsurface_p.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <qwayland-plugin-manager-v1.h>
#include <QtWaylandClient/private/qwaylandwindow_p.h>
#include <QtWaylandClient/private/qwaylandscreen_p.h>
#include <wayland-client-protocol.h>

namespace Plugin {
wl_output *InputOrigin::output() const
{
    if (!screen || !source)
        return nullptr;
    auto native = dynamic_cast<QtWaylandClient::QWaylandScreen *>(screen->handle());
    return native ? native->output() : nullptr;
}

void PluginManagerIntegration::rememberInput(const QString &plugin, const QString &key, const InputOrigin &origin)
{
    const auto id = qMakePair(plugin, key);
    if (m_inputs.value(id).source != origin.source) {
        connect(origin.source, &QObject::destroyed, this, [this, id] {
            if (!m_inputs.value(id).source)
                m_inputs.remove(id);
        });
    }
    m_inputs.insert(id, origin);
}

InputOrigin PluginManagerIntegration::inputFor(const QString &plugin, const QString &key) const
{
    return m_inputs.value(qMakePair(plugin, key));
}

PluginManagerIntegration::PluginManagerIntegration()
    : QWaylandShellIntegrationTemplate<PluginManagerIntegration>(1)
    , m_dockPosition(0)
    , m_dockColorType(0)
{
    qInfo() << "PluginManagerIntegration22";
}

PluginManagerIntegration::~PluginManagerIntegration()
{

}

QtWaylandClient::QWaylandShellSurface *PluginManagerIntegration::createShellSurface(QtWaylandClient::QWaylandWindow *window)
{
    qInfo() << "PluginManagerIntegration2::createShellSurface";
    if (EmbedPlugin::contains(window->window())) {
        return new PluginSurface(this, window);
    }

    if (PluginPopup::contains(window->window())) {
        return new PluginPopupSurface(this, window);
    }

    if (tryCreatePopupForSubWindow(window->window())) {
        return new PluginPopupSurface(this, window);
    }

    qWarning() << "create plugin surface failed, unknown window type";
    return nullptr;
}


void PluginManagerIntegration::requestMessage(const QString &plugin_id, const QString &item_key, const QString &msg)
{
    request_message(plugin_id, item_key, msg);
}

bool PluginManagerIntegration::moveXembedWindow(uint32_t xembedWinId, const QString &pluginId, const QString &itemKey)
{
    const auto origin = inputFor(pluginId, itemKey);
    auto output = origin.output();
    if (!output || !origin.serial)
        return false;

    auto callback = move_xembed_window(xembedWinId, pluginId, itemKey, output, origin.serial);
    if (!callback)
        return false;

    QEventLoop loop;
    static const wl_callback_listener listener = {
        [](void *data, struct wl_callback *, uint32_t result) {
            auto *loop = static_cast<QEventLoop *>(data);
            if (loop->isRunning())
                loop->exit(result == 0 ? 1 : 0);
        }
    };
    wl_callback_add_listener(callback, &listener, &loop);

    // The input origin can disappear while the nested event loop is running.
    connect(origin.source, &QObject::destroyed, &loop, &QEventLoop::quit);
    connect(origin.screen, &QObject::destroyed, &loop, &QEventLoop::quit);
    QTimer::singleShot(3000, &loop, &QEventLoop::quit);
    const bool moved = loop.exec() == 1;

    // Destroy the proxy before the stack listener data goes out of scope.
    wl_callback_destroy(callback);
    return moved && origin.source && origin.screen;
}

void PluginManagerIntegration::plugin_manager_v1_position_changed(uint32_t dock_position)
{
    if (dock_position != m_dockPosition) {
        m_dockPosition = dock_position;
        Q_EMIT dockPositionChanged(m_dockPosition);
    }
}

void PluginManagerIntegration::plugin_manager_v1_color_theme_changed(uint32_t dock_color_theme)
{
    if (dock_color_theme != m_dockColorType) {
        m_dockColorType = dock_color_theme;
        Q_EMIT dockColorThemeChanged(m_dockColorType);
    }
}

void PluginManagerIntegration::plugin_manager_v1_event_message(const QString &msg)
{
    const auto message = QJsonDocument::fromJson(msg.toUtf8()).object();
    const auto data = message.value(Dock::MSG_DATA);
    if (message.value(Dock::MSG_TYPE) == Dock::MSG_DOCK_FASHION_MODE && data.isBool()) {
        auto *app = QCoreApplication::instance();
        const auto mode = QVariant::fromValue(data.toBool() ? Dock::Fashion : Dock::Efficient);
        if (app->property(PROP_DISPLAY_MODE) != mode) {
            app->setProperty(PROP_DISPLAY_MODE, mode);
            Q_EMIT PlatformInterfaceProxy::instance()->displayModeChanged();
        }
    }
    Q_EMIT eventMessage(msg);
}

void PluginManagerIntegration::plugin_manager_v1_active_color_changed(const QString &active_color, const QString &dark_active_color)
{
    PlatformInterfaceProxy::instance()->setActiveColor(QColor(active_color));
    PlatformInterfaceProxy::instance()->setDarkActiveColor(QColor(dark_active_color));
}

void PluginManagerIntegration::plugin_manager_v1_font_changed(const QString &font_name, int32_t font_point_size)
{
    PlatformInterfaceProxy::instance()->setFontName(font_name.toLocal8Bit());
    PlatformInterfaceProxy::instance()->setFontPointSize(font_point_size);
}

void PluginManagerIntegration::plugin_manager_v1_theme_changed(const QString &theme_name, const QString &icon_theme_name)
{
    PlatformInterfaceProxy::instance()->setThemeName(theme_name.toLocal8Bit());
    PlatformInterfaceProxy::instance()->setIconThemeName(icon_theme_name.toLocal8Bit());
}

bool PluginManagerIntegration::tryCreatePopupForSubWindow(QWindow *window)
{
    auto parentWindow = window->transientParent();
    if (!parentWindow)
        return false;

    if (auto plugin = EmbedPlugin::getWithoutCreating(parentWindow)) {
        auto pluginPopup = PluginPopup::get(window);
        pluginPopup->setPopupType(Plugin::PluginPopup::PopupTypeTooltip);
        pluginPopup->setPluginId(plugin->pluginId());
        pluginPopup->setItemKey(plugin->itemKey());
        auto pluginPos = plugin->pluginPos();
        pluginPopup->setX(pluginPos.x() + window->x());
        pluginPopup->setY(pluginPos.y() + window->y());
        return true;
    }

    if (auto plugin = PluginPopup::getWithoutCreating(parentWindow)) {
        auto pluginPopup = PluginPopup::get(window);
        pluginPopup->setPopupType(Plugin::PluginPopup::PopupTypeSubPopup);
        pluginPopup->setPluginId(plugin->pluginId());
        pluginPopup->setItemKey(plugin->itemKey());
        // TODO submenu window's x is changed to zero from parent menu's with when it repeated open.
        window->setX(parentWindow->width());
        const auto parentPos = plugin->pluginPos();
        int yOffset = window->y() - parentWindow->y();
        if (auto *menu = qobject_cast<QMenu *>(QWidget::find(parentWindow->winId()))) {
            if (auto *action = menu->activeAction())
                yOffset = menu->actionGeometry(action).top();
        }

        pluginPopup->setX(parentPos.x() + parentWindow->width());
        pluginPopup->setY(parentPos.y() + yOffset);
        return true;
    }

    return false;
}

}
