// SPDX-FileCopyrightText: 2024 - 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "abstracttrayprotocol.h"
#include "traymanager1interface.h"

#include <cstdint>

#include <qobjectdefs.h>
#include <qpoint.h>
#include <qtimer.h>
#include <xcb/xproto.h>
#include <xcb/composite.h>
#include <xcb/xcb_image.h>

class FdoSelectionManager;
namespace tray {
class XembedProtocol : public AbstractTrayProtocol, public QAbstractNativeEventFilter
{
    Q_OBJECT

public:
    XembedProtocol(QObject *parent = nullptr);
    ~XembedProtocol();

public Q_SLOTS:
    void onRemoveItemByPid(uint pid);

protected:
    bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result) override;

private Q_SLOTS:
    void onTrayIconsChanged();

private:
    TrayManager* m_trayManager;
    FdoSelectionManager *m_selectionManager = nullptr;
    QHash<uint32_t, QSharedPointer<AbstractTrayProtocolHandler>> m_registedItem;
    QHash<uint, uint> m_item2Pid;
};

class XembedProtocolHandler : public AbstractTrayProtocolHandler
{
    Q_OBJECT

public:
    XembedProtocolHandler(const uint32_t& id, QObject *parent = nullptr);
    ~XembedProtocolHandler();

    virtual uint32_t windowId() const override;

    // Checks whether an X11 window is managed by this handler (the reparented
    // icon window or its container). Used by nativeEventFilter to only handle
    // LEAVE_NOTIFY of its own windows, avoiding shape event storms triggered by
    // other clients' windows.
    bool ownsX11Window(const xcb_window_t& window) const;

    // Invalidates ownership when the embedded icon window is destroyed. X11 may
    // reuse the window ID, so we must stop claiming it and drop the cached
    // input shape to avoid mismatching a recycled ID.
    void invalidate();

    virtual QString id() const override;
    
    virtual QString title() const override;
    virtual QString status() const override;

    virtual QString category() const override;

    virtual QIcon overlayIcon() const override;
    virtual QIcon attentionIcon() const override;
    virtual QIcon icon() const override;
    virtual void refreshIcon() override;

    virtual bool enabled() const override;

public Q_SLOTS:
    void xembedTrayIconChanged(uint32_t windowId);

private:
    void generateId();
    QPixmap getPixmapFromWidnow();
    void initX11resources();

    void sendHover();
    void sendClick(uint8_t mouseButton);

    // Re-evaluates whether the tray item should be enabled (icon readable or
    // attention active) and emits enabledChanged on transition. Called after
    // every icon (re)capture so a handler that was created before the client
    // drew its icon is not stuck disabled forever.
    void updateEnabledState();

    [[nodiscard]] bool updateEmbedWindowPosForGetInputEvent(QPoint &position);

protected:
    virtual bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum InjectMode {
        Direct,
        XTest,
    };

    // Maximum number of 200ms retries when the embedded client has not drawn
    // its icon yet (10s total). After that the handler stays disabled, but a
    // later redraw can still enable it via the attention timer chain.
    static constexpr int MaxIconRetries = 50;

    bool m_enabled;
    bool m_owned;
    bool m_movePending = false;
    uint32_t m_windowId;
    xcb_window_t m_containerWid;
    QPixmap m_icon;
    QPixmap m_attentionIcon;
    InjectMode m_injectMode;
    QString m_id;
    int m_iconRetryCount = 0;

    QTimer *m_hoverTimer;
    QTimer *m_attentionTimer;
    QTimer *m_iconUpdateTimer;
};
}

