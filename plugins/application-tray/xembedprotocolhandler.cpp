// SPDX-FileCopyrightText: 2024 - 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "abstracttrayprotocol.h"
#include "traymanager1interface.h"
#include "xembedprotocolhandler.h"
#include "fdoselectionmanager.h"

#include "util.h"
#include "plugin.h"

#include <QBitmap>
#include <QWindow>
#include <QMouseEvent>
#include <QPointer>
#include <QGuiApplication>
#include <QtMath>
#include <DWindowManagerHelper>

#include <xcb/xcb.h>
#include <xcb/xtest.h>
#include <xcb/xcb_event.h>

#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>

DGUI_USE_NAMESPACE
#define WM_HELPER DWindowManagerHelper::instance()

namespace tray {
extern uint16_t trayIconSize;
static QString xembedPfrefix = QStringLiteral("XEMBED:");

XembedProtocol::XembedProtocol(QObject *parent)
    : AbstractTrayProtocol(parent)
    , m_trayManager(new TrayManager("org.deepin.dde.TrayManager1", "/org/deepin/dde/TrayManager1", QDBusConnection::sessionBus(), this))
{
    qApp->installNativeEventFilter(this);

    connect(m_trayManager, &TrayManager::Added, this, &XembedProtocol::onTrayIconsChanged);
    connect(m_trayManager, &TrayManager::Removed, this, &XembedProtocol::onTrayIconsChanged);

    QMetaObject::invokeMethod(this, &XembedProtocol::onTrayIconsChanged, Qt::QueuedConnection);

    if ((qgetenv("XDG_SESSION_TYPE") == "wayland") && UTIL->isXAvaliable()) {
        qWarning() << "Not running on X11, registering FDO selection manager";
        m_selectionManager = new FdoSelectionManager(this);
    }

    QTimer::singleShot(0, this, [this](){
        m_trayManager->Manage();
    });
}

XembedProtocol::~XembedProtocol()
{
    m_registedItem.clear();
}

bool XembedProtocol::nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result)
{
    Q_UNUSED(result)

    if (eventType != "xcb_generic_event_t") {
        return false;
    }

    auto *ev = static_cast<xcb_generic_event_t *>(message);

    const auto responseType = XCB_EVENT_RESPONSE_TYPE(ev);
    if (responseType == XCB_LEAVE_NOTIFY) {
        xcb_leave_notify_event_t *lE = (xcb_leave_notify_event_t *)ev;

        // Only handle LEAVE_NOTIFY for windows we actually manage (created or
        // reparented). Previously every client window's LEAVE_NOTIFY was handled,
        // so a leave event from any X11 client (wine WeCom, nm-applet, etc.)
        // triggered setX11WindowInputShape, which in turn caused another
        // enter/leave recomputation, forming an event-storm infinite loop.
        const xcb_window_t eventWindow = lE->event;
        bool managed = false;
        for (auto it = m_registedItem.cbegin(); it != m_registedItem.cend(); ++it) {
            auto handler = it.value().dynamicCast<XembedProtocolHandler>();
            if (handler && handler->ownsX11Window(eventWindow)) {
                managed = true;
                break;
            }
        }
        if (!managed) {
            return false;
        }

        UTIL->setX11WindowInputShape(eventWindow, QSize(0, 0));
        return true;
    } else if (responseType == XCB_DESTROY_NOTIFY) {
        // The embedded client may destroy its icon window asynchronously; the
        // DBus notification that removes the handler can lag behind by up to
        // 200 ms. During that window X11 may recycle the destroyed window ID,
        // so drop ownership synchronously here instead of waiting for the
        // delayed tray-change callback.
        auto *dE = reinterpret_cast<xcb_destroy_notify_event_t *>(ev);
        const xcb_window_t destroyedWindow = dE->window;
        for (auto it = m_registedItem.cbegin(); it != m_registedItem.cend(); ++it) {
            auto handler = it.value().dynamicCast<XembedProtocolHandler>();
            if (handler && handler->ownsX11Window(destroyedWindow)) {
                handler->invalidate();
                break;
            }
        }
        // Fall through without consuming the event so FdoSelectionManager can
        // still observe the destroy and undock the icon.
    }

    return false;
}

void XembedProtocol::onTrayIconsChanged()
{
    QTimer::singleShot(200, this,[this](){
        auto currentRegistedItems = m_trayManager->trayIcons();

        if (currentRegistedItems == m_registedItem.keys()) {
            return;
        }

        for (auto currentRegistedItem : currentRegistedItems) {
            if (!m_registedItem.contains(currentRegistedItem)) {
                auto trayHandler = QSharedPointer<XembedProtocolHandler>(new XembedProtocolHandler(currentRegistedItem));
                uint pid = UTIL->getWindowPid(trayHandler->windowId());
                if (registeredMap[pid] == SNI)
                    continue;
                registeredMap[pid] = XEMBED;
                m_item2Pid[currentRegistedItem] = pid;
                connect(m_trayManager, &TrayManager::Changed, trayHandler.get(), &XembedProtocolHandler::xembedTrayIconChanged);
                m_registedItem.insert(currentRegistedItem, trayHandler);
                Q_EMIT AbstractTrayProtocol::trayCreated(trayHandler.get());
            }
        }

        for (auto alreadyRegistedItem : m_registedItem.keys()) {
            if (!currentRegistedItems.contains(alreadyRegistedItem)) {
                if (auto value = m_registedItem.value(alreadyRegistedItem, nullptr)) {
                    auto handler = value.dynamicCast<XembedProtocolHandler>();
                    if (handler) {
                        handler->invalidate();
                    }
                    uint pid = m_item2Pid[alreadyRegistedItem];
                    registeredMap.remove(pid);
                    m_item2Pid.remove(alreadyRegistedItem);
                    m_registedItem.remove(alreadyRegistedItem);
                }
            }
        }
    });

}

void XembedProtocol::onRemoveItemByPid(uint pid)
{
    const auto keys = m_registedItem.keys();
    auto it = std::find_if(keys.begin(), keys.end(), [this, pid] (uint id) { return pid == m_item2Pid[id]; });
    if (it != keys.end()) {
        if (auto handler = m_registedItem.value(*it).dynamicCast<XembedProtocolHandler>()) {
            handler->invalidate();
        }
        m_item2Pid.remove(*it);
        m_registedItem.remove(*it);
    }
}

XembedProtocolHandler::XembedProtocolHandler(const uint32_t& id, QObject* parent)
    : AbstractTrayProtocolHandler(parent)
    , m_enabled(false)
    , m_owned(true)
    , m_windowId(id)
    , m_containerWid(0)
    , m_hoverTimer(new QTimer(this))
    , m_attentionTimer(new QTimer(this))
    , m_iconUpdateTimer(new QTimer(this))
{
    generateId();

    m_hoverTimer->setSingleShot(true);
    m_hoverTimer->setInterval(500);

    m_attentionTimer->setSingleShot(true);
    m_attentionTimer->setInterval(100);

    m_iconUpdateTimer->setSingleShot(true);
    m_iconUpdateTimer->setInterval(200);

    connect(m_hoverTimer, &QTimer::timeout, this, &XembedProtocolHandler::sendHover);
    connect(m_attentionTimer, &QTimer::timeout, this, [this](){
        m_attentionIcon = getPixmapFromWidnow();
        Q_EMIT attentionIconChanged();
        m_iconUpdateTimer->start();
    });

    // Re-captures the icon whenever the client redraws it (triggered by
    // attention updates). Also re-evaluates the enabled state: if the icon was
    // not readable yet (e.g. the client had not drawn into the freshly embedded
    // window), keep retrying so the tray item is shown as soon as it is.
    connect(m_iconUpdateTimer, &QTimer::timeout, this, [this](){
        m_icon = getPixmapFromWidnow();
        Q_EMIT AbstractTrayProtocolHandler::iconChanged();
        updateEnabledState();
        // If the icon is still not readable, keep retrying (bounded) so a
        // handler created before the client drew its icon is not stuck
        // disabled forever. A later redraw also re-enters this path via the
        // attention timer chain, so stopping here is safe.
        if (!m_enabled && m_iconRetryCount < MaxIconRetries) {
            ++m_iconRetryCount;
            m_iconUpdateTimer->start();
        }
    });

    QMetaObject::invokeMethod(this, &XembedProtocolHandler::initX11resources, Qt::QueuedConnection);
}

XembedProtocolHandler::~XembedProtocolHandler()
{
    if (m_containerWid) {
        xcb_destroy_window(Util::instance()->getX11Connection(), m_containerWid);
        Util::instance()->removeX11WindowInputShapeRecord(m_containerWid);
    }
    // The icon window itself also gets its input shape cached when
    // nativeEventFilter processes its LEAVE_NOTIFY. Drop that record too, so
    // a recycled X11 window ID is never mistaken for an already-shaped window.
    Util::instance()->removeX11WindowInputShapeRecord(m_windowId);
    UTIL->removeUniqueId(m_id);
}

void XembedProtocolHandler::generateId()
{
    auto id = xembedPfrefix + UTIL->getProcExe(UTIL->getWindowPid(m_windowId));
    m_id = UTIL->generateUniqueId(id);
}

uint32_t XembedProtocolHandler::windowId() const
{
    return m_windowId;
}

bool XembedProtocolHandler::ownsX11Window(const xcb_window_t& window) const
{
    // Only recognize the tray icon window we reparented and the container
    // window we created for it, and only while the handler still owns them.
    // After invalidate() the embedded icon is gone and X11 may recycle the
    // window ID, so we must stop claiming ownership.
    return m_owned && (window == m_windowId || window == m_containerWid);
}

void XembedProtocolHandler::invalidate()
{
    if (!m_owned) {
        return;
    }
    m_owned = false;
    // Drop the cached input shapes now: X11 may reuse these window IDs, and a
    // stale "already 0x0" record would make the idempotency guard skip real
    // shape requests for a new, unrelated window.
    Util::instance()->removeX11WindowInputShapeRecord(m_windowId);
    if (m_containerWid) {
        Util::instance()->removeX11WindowInputShapeRecord(m_containerWid);
    }
}

QString XembedProtocolHandler::id() const
{
    return m_id;
}

QString XembedProtocolHandler::title() const
{
    return UTIL->getX11WindowName(m_windowId);
}

QString XembedProtocolHandler::status() const
{
    return "";
}

QString XembedProtocolHandler::category() const
{
    return "Application";
}

QIcon XembedProtocolHandler::overlayIcon() const
{
    return QIcon();
}

QIcon XembedProtocolHandler::attentionIcon() const
{
    return m_attentionIcon;
}

QIcon XembedProtocolHandler::icon() const
{
    return m_icon;
}

void XembedProtocolHandler::refreshIcon()
{
    const QPixmap icon = getPixmapFromWidnow();
    if (icon.isNull())
        return;

    m_icon = icon;
    Q_EMIT iconChanged();
    updateEnabledState();
}

bool XembedProtocolHandler::enabled() const
{
    return m_enabled;
}

void XembedProtocolHandler::updateEnabledState()
{
    const bool enable = !m_icon.isNull() || m_attentionTimer->isActive();
    if (m_enabled != enable) {
        m_enabled = enable;
        Q_EMIT AbstractTrayProtocolHandler::enabledChanged();
    }
}

void XembedProtocolHandler::xembedTrayIconChanged(uint32_t windowId)
{
    if (windowId != m_windowId) return;
    m_attentionTimer->start();
}


bool XembedProtocolHandler::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == window()) {
        // 有透明通道时，可以做到container一直透明隐藏，就走Enter触发
        // 没有透明通道时，走旧dock的方式 QEvent::Move防止在 dock/container 之前一直切换
        if ((event->type() == QEvent::MouseMove)) {
            m_hoverTimer->start();
        } else if (event->type() == QEvent::Leave && m_hoverTimer->isActive()) {
            m_hoverTimer->stop();
        } else if (event->type() == QEvent::MouseButtonRelease) {
            if (m_hoverTimer->isActive()) {
                m_hoverTimer->stop();
            }

            auto p = UTIL->getMousePos();
            auto mouseEvent = static_cast<QMouseEvent*>(event);
            QPointer<QObject> safeWatched(watched);
            sendClick(mouseEvent->button());
            if (!safeWatched)
                return true;
        }
    }
    return false;
}

void XembedProtocolHandler::initX11resources()
{
    auto c = Util::instance()->getX11Connection();
    auto screen = xcb_setup_roots_iterator(xcb_get_setup(c)).data;

    // 选出 32 位 TrueColor visual，与 _NET_SYSTEM_TRAY_VISUAL 广告保持一致。
    // freedesktop system-tray spec 要求：广告了 _NET_SYSTEM_TRAY_VISUAL 的 tray，
    // 其 socket 容器也必须用同一 visual 创建，否则被 reparent 进来的 ARGB icon
    // 在 XWayland rootless 等 composite 环境下会丢失 alpha 通道（变黑）。
    xcb_visualid_t containerVisual = screen->root_visual;
    uint8_t containerDepth = 24;
    xcb_depth_iterator_t depthIt = xcb_screen_allowed_depths_iterator(screen);
    while (depthIt.rem) {
        if (depthIt.data->depth == 32) {
            xcb_visualtype_iterator_t visIt = xcb_depth_visuals_iterator(depthIt.data);
            while (visIt.rem) {
                if (visIt.data->_class == XCB_VISUAL_CLASS_TRUE_COLOR) {
                    containerVisual = visIt.data->visual_id;
                    containerDepth = 32;
                    break;
                }
                xcb_visualtype_next(&visIt);
            }
            break;
        }
        xcb_depth_next(&depthIt);
    }

    m_containerWid = xcb_generate_id(c);

    // 32 位 visual 需要独立的 Colormap（不能复用 root 的）
    xcb_colormap_t cmap = XCB_NONE;
    if (containerDepth == 32) {
        cmap = xcb_generate_id(c);
        xcb_create_colormap(c, XCB_COLORMAP_ALLOC_NONE, cmap, screen->root, containerVisual);
    }

    uint32_t values[5];
    int i = 0;
    uint32_t mask = XCB_CW_BACK_PIXEL | XCB_CW_BORDER_PIXEL |
                    XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK;
    values[i++] = 0;        // back_pixel: ARGB 下 alpha=0，完全透明
    values[i++] = 0;        // border_pixel: 必须显式设置，否则用默认深度颜色
    values[i++] = true;     // bypass WM
    values[i++] = XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_LEAVE_WINDOW | XCB_EVENT_MASK_ENTER_WINDOW;
    if (containerDepth == 32) {
        mask |= XCB_CW_COLORMAP;
        values[i++] = cmap;
    }

    xcb_create_window(c,
                      containerDepth,
                      m_containerWid,
                      screen->root,
                      0,
                      0,
                      1, 1,
                      0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT,
                      containerVisual,
                      mask,
                      values);

    // 24 位时代 socket 自带不透明黑底，需要 opacity=0 把它整体隐藏；
    // 改 32 位后 background_pixel=0 已使其完全透明，不再需要 opacity=0，
    // 否则会与 icon 自身的 alpha 叠加产生副作用。
    UTIL->setX11WindowInputShape(m_containerWid, QSize());

    xcb_map_window(c, m_containerWid);

    xcb_reparent_window(c, m_windowId, m_containerWid, 0, 0);
    xcb_composite_redirect_window(c, m_windowId, XCB_COMPOSITE_REDIRECT_MANUAL);
    xcb_change_save_set(c, XCB_SET_MODE_INSERT, m_windowId);
    UTIL->sendXembedMessage(m_windowId, 0, 0, m_containerWid, 0);

    xcb_map_window(c, m_windowId);
    xcb_clear_area(c, 0, m_windowId, 0, 0, 1, 1);
    xcb_flush(c);

    auto waCookie = xcb_get_window_attributes(c, m_windowId);
    QSharedPointer<xcb_get_window_attributes_reply_t> windowAttributes(xcb_get_window_attributes_reply(c, waCookie, nullptr), [](xcb_get_window_attributes_reply_t* ptr){ free(ptr); });
    if (windowAttributes && !(windowAttributes->all_event_masks & XCB_EVENT_MASK_BUTTON_PRESS)) {
        m_injectMode = XTest;
    }

    QTimer::singleShot(100, this, [this](){
        m_icon = getPixmapFromWidnow();

        Q_EMIT AbstractTrayProtocolHandler::iconChanged();
        updateEnabledState();
        // The embedded client may take a moment to draw its icon after being
        // re-parented and mapped; if the icon is not readable yet, keep polling
        // so the tray item appears once the client has actually rendered.
        if (!m_enabled && m_iconRetryCount < MaxIconRetries) {
            ++m_iconRetryCount;
            m_iconUpdateTimer->start();
        }
    });
}

QPixmap XembedProtocolHandler::getPixmapFromWidnow()
{
    QImage image = UTIL->getX11WindowImageNonComposite(m_windowId);
    if (image.isNull())
        return {};

    const qreal dpr = window() ? window()->devicePixelRatioF() : qApp->devicePixelRatio();
    const int size = qMax(1, qRound(trayIconSize * dpr));

    QPixmap pixmap = QPixmap::fromImage(image);
    if (pixmap.size() != QSize(size, size))
        pixmap = pixmap.scaled(size, size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    pixmap.setDevicePixelRatio(dpr);

    return pixmap;
}

bool XembedProtocolHandler::updateEmbedWindowPosForGetInputEvent(QPoint &position)
{
    if (!m_owned || !m_containerWid || m_movePending)
        return false;

    if (qgetenv("XDG_SESSION_TYPE") == "wayland") {
        auto plugin = window() ? Plugin::EmbedPlugin::getWithoutCreating(window()->windowHandle()) : nullptr;
        if (!plugin)
            return false;

        QPointer<XembedProtocolHandler> self(this);
        QPointer<Plugin::EmbedPlugin> safePlugin(plugin);
        bool moved = false;
        m_movePending = true;
        plugin->requestMoveXembedWindow(m_containerWid, moved);
        if (!self)
            return false;
        m_movePending = false;
        if (!moved || !safePlugin || !m_owned)
            return false;
    } else {
        QPoint p = UTIL->getMousePos();
        UTIL->moveX11Window(m_containerWid, p.x(), p.y());
    }

    // make window normal and above for get input
    UTIL->setX11WindowInputShape(m_containerWid, QSize(1, 1));
    position = UTIL->getX11WindowGeometry(m_containerWid).topLeft();
    return true;
}

void XembedProtocolHandler::sendHover()
{
    QPoint p;
    if (!updateEmbedWindowPosForGetInputEvent(p))
        return;

    Display *display = UTIL->getDisplay();

    if (m_injectMode == XTest) {
        // fake enter event
        XTestFakeMotionEvent(display, 0, p.x(), p.y(), CurrentTime);
        XFlush(display);
    } else {
        // 发送 montion notify event到client，实现hover事件
        xcb_motion_notify_event_t* event = new xcb_motion_notify_event_t;
        memset(event, 0x00, sizeof(xcb_motion_notify_event_t));
        event->response_type = XCB_MOTION_NOTIFY;
        event->event = m_windowId;
        event->same_screen = 1;
        event->root = UTIL->getRootWindow();
        event->time = 0;
        event->root_x = p.x();
        event->root_y = p.y();
        event->event_x = 0;
        event->event_y = 0;
        event->child = 0;
        event->state = 0;
        xcb_send_event(UTIL->getX11Connection(), false, m_windowId, XCB_EVENT_MASK_POINTER_MOTION, (char*)event);
        delete event;
        xcb_flush(UTIL->getX11Connection());
    }
}

void XembedProtocolHandler::sendClick(uint8_t qMouseButton)
{
    uint8_t mouseButton = XCB_BUTTON_INDEX_1;
    switch (qMouseButton) {
    case Qt::MiddleButton:
        mouseButton = XCB_BUTTON_INDEX_2;
        break;
    case Qt::RightButton:
        mouseButton = XCB_BUTTON_INDEX_3;
        break;
    }

    auto c = UTIL->getX11Connection();
    auto dis = UTIL->getDisplay();

    auto cookieSize = xcb_get_geometry(c, m_windowId);
    QSharedPointer<xcb_get_geometry_reply_t> clientGeom(xcb_get_geometry_reply(c, cookieSize, nullptr), [](xcb_get_geometry_reply_t* ptr){ free(ptr); });

    if (!clientGeom) {
        return;
    }

    QPoint p;
    if (!updateEmbedWindowPosForGetInputEvent(p))
        return;
    if (m_injectMode == Direct) {
        QSharedPointer<xcb_button_press_event_t> pressEvent =QSharedPointer<xcb_button_press_event_t>(new xcb_button_press_event_t);
        memset(pressEvent.get(), 0x00, sizeof(xcb_button_press_event_t));
        pressEvent->response_type = XCB_BUTTON_PRESS;
        pressEvent->event = m_windowId;
        pressEvent->time = XCB_CURRENT_TIME;
        pressEvent->same_screen = 1;
        pressEvent->root = Util::instance()->getRootWindow();
        pressEvent->root_x = p.x();
        pressEvent->root_y = p.y();
        pressEvent->event_x = static_cast<int16_t>(0);
        pressEvent->event_y = static_cast<int16_t>(0);
        pressEvent->child = 0;
        pressEvent->state = 0;
        pressEvent->detail = mouseButton;
        xcb_send_event(c, false, m_windowId, XCB_EVENT_MASK_BUTTON_PRESS, (char *)pressEvent.get());

        QSharedPointer<xcb_button_release_event_t> releaseEvent = QSharedPointer<xcb_button_release_event_t>(new xcb_button_release_event_t);
        memset(releaseEvent.get(), 0x00, sizeof(xcb_button_release_event_t));
        releaseEvent->response_type = XCB_BUTTON_RELEASE;
        releaseEvent->event = m_windowId;
        releaseEvent->time = XCB_CURRENT_TIME;
        releaseEvent->same_screen = 1;
        releaseEvent->root = Util::instance()->getRootWindow();
        releaseEvent->root_x = p.x();
        releaseEvent->root_y = p.y();
        releaseEvent->event_x = static_cast<int16_t>(0);
        releaseEvent->event_y = static_cast<int16_t>(0);
        releaseEvent->child = 0;
        releaseEvent->state = 0;
        releaseEvent->detail = mouseButton;
        xcb_send_event(c, false, m_windowId, XCB_EVENT_MASK_BUTTON_RELEASE, (char *)releaseEvent.get());
    } else {
        XTestFakeMotionEvent(dis, 0, p.x(), p.y(), CurrentTime);
        XFlush(dis);
        XTestFakeButtonEvent(dis, mouseButton, true, 0);
        XFlush(dis);
        XTestFakeButtonEvent(dis, mouseButton, false, 0);
        XFlush(dis);
    }

    xcb_flush(c);
    QTimer::singleShot(100, this, [this](){
        if (m_owned)
            UTIL->setX11WindowInputShape(m_containerWid, QSize(0, 0));
    });
}
}
