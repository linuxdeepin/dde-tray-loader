// SPDX-FileCopyrightText: 2011 - 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: LGPL-3.0-or-later

#ifndef PLUGINSITEM_H
#define PLUGINSITEM_H

#include "pluginsiteminterface_v2.h"
#include "dockdbusproxy.h"

#include <QByteArray>
#include <QWidget>

const int Attribute_ForceUnDock = 0x800000;

class DockContextMenu;
class PluginInteractionConfig;
namespace tray {
class XdgActivation;
}

class PluginItem : public QWidget
{
    Q_OBJECT

public:
    explicit PluginItem(PluginsItemInterface *pluginsItemInterface, const QString &itemKey, QWidget *parent = nullptr);
    ~PluginItem() override;

    void updateItemWidgetSize(const QSize &size);

    int pluginFlags() const;
    void setPluginFlags(int flags);
    virtual void init();

    QString pluginId() const { return m_pluginsItemInterface->pluginName(); }
    virtual QString itemKey() const { return m_itemKey; }

    void updatePluginContentMargin(int spacing);

    static bool isForceUndock(int pluginFlag);

    int getSpacing() const { return m_spacing; }

signals:
    void recvMouseEvent(int type);
    void sigRequestShutdown(const QString &type);
    void appletOpened(QWidget *applet);

protected:
    void mousePressEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void moveEvent(QMoveEvent *e) override;
    void paintEvent(QPaintEvent *event) override;

    virtual QWidget *centralWidget();
    virtual QMenu *pluginContextMenu();
    virtual QWidget *pluginTooltip();

    PluginsItemInterface * pluginsItemInterface();
    void initPluginMenu();
    void prepareMenuActivation();
    QWidget *itemTooltip(const QString &itemKey);
    bool executeCommand();

private:
    QWidget *itemPopupApplet();
    bool panelPopupExisted() const;
    bool embedPanelPopupExisted() const;
    void closeToolTip();

private:
    void updatePopupSize(const QRect &rect);
    void handleShutDownMenu(const QString &menuId);

protected:
    QString m_itemKey;
    PluginsItemInterface *m_pluginsItemInterface;
    QMenu *m_menu;
    QScopedPointer<DockDBusProxy> m_dbusProxy;

private:
    QTimer* m_tooltipTimer;
    QPointer<QWidget> m_tipsWidget;
    PluginInteractionConfig *m_interactionConfig = nullptr;

    QAction *m_unDockAction = nullptr;
    QScopedPointer<tray::XdgActivation> m_menuActivation;
    QByteArray m_menuActivationToken;
    int m_pluginFlags = 0;
    int m_spacing = 0;
};

#endif // PLUGINSITEM_H

