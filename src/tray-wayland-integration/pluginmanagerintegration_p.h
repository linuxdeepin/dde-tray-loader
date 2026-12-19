// SPDX-FileCopyrightText: 2023 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "qwayland-plugin-manager-v1.h"
#include <wayland-client-protocol.h>
#include <QPointer>
#include <QScreen>

#include <QtWaylandClient/private/qwaylandshellintegration_p.h>

namespace Plugin {
struct InputOrigin
{
    QPointer<QScreen> screen;
    QPointer<QObject> source;
    uint32_t serial = 0;
    QPoint position;
    wl_output *output() const;
};


class PluginManagerIntegration : public QtWaylandClient::QWaylandShellIntegrationTemplate<PluginManagerIntegration>, public QtWayland::plugin_manager_v1
{
    Q_OBJECT
public:
    PluginManagerIntegration();
    ~PluginManagerIntegration() override;

    QtWaylandClient::QWaylandShellSurface *createShellSurface(QtWaylandClient::QWaylandWindow *window) override;

public:
    void rememberInput(const QString &plugin, const QString &key, const InputOrigin &origin);
    InputOrigin inputFor(const QString &plugin, const QString &key) const;
    void requestMessage(const QString &plugin_id, const QString &item_key, const QString &msg);
    struct ::wl_callback *moveXembedWindow(uint32_t xembedWinId, const QString &pluginId, const QString &itemKey);
    void xembedWindowMovedCallback();

Q_SIGNALS:
    void eventMessage(const QString &msg);
    void dockPositionChanged(uint32_t position);
    void xembedWindowMoved();
    void dockColorThemeChanged(uint32_t colorType);

protected:
    void plugin_manager_v1_position_changed(uint32_t dock_position) override;
    void plugin_manager_v1_color_theme_changed(uint32_t dock_color_theme) override;
    void plugin_manager_v1_event_message(const QString &msg) override;
    void plugin_manager_v1_active_color_changed(const QString &active_color, const QString &dark_active_color) override;
    void plugin_manager_v1_font_changed(const QString &font_name, int32_t font_point_size) override;
    void plugin_manager_v1_theme_changed(const QString &theme_name, const QString &icon_theme_name) override;

private:
    bool tryCreatePopupForSubWindow(QWindow *window);

private:
    QMap<QPair<QString, QString>, InputOrigin> m_inputs;
    uint32_t m_dockPosition;
    uint32_t m_dockColorType;
    static PluginManagerIntegration *s_instance;
};

}
