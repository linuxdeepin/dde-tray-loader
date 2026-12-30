// SPDX-FileCopyrightText: 2024 - 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sniprotocolhandler.h"
#include "activationposition.h"
#include "abstracttrayprotocol.h"
#include "statusnotifieriteminterface.h"

#include "util.h"
#include "plugin.h"
#include "xdgactivation.h"

#include "dbusmenuimporter.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QMouseEvent>
#include <QPromise>
#include <QWindow>
#include <QThreadPool>
#include <QRunnable>
#include <DFontSizeManager>

#include <DGuiApplicationHelper>
#include <private/qobject_p.h>
#include <private/qmenu_p.h>

DGUI_USE_NAMESPACE

// Q_LOGGING_CATEGORY(sniTrayLod, "dde.shell.tray.sni")

namespace tray {
static QString sniPfrefix = QStringLiteral("SNI:");

class DBusMenu : public DBusMenuImporter {
public:
    DBusMenu(const QString &service, const QString &path, QObject *parent = 0)
        : DBusMenuImporter(service, path, parent)
    {
        QObject::connect(this, &DBusMenuImporter::menuUpdated, this, [this] (QMenu *menu) {
            menu->setFixedSize(menu->sizeHint());
            // TODO 删除 QMenu 的滚动功能，修复首次子菜单显示滚动指示器问题
            if (auto dp = static_cast<QMenuPrivate*>(QObjectPrivate::get(menu))) {
                if (auto scroll = dp->scroll) {
                    scroll->scrollFlags = QMenuPrivate::QMenuScroller::ScrollNone;
                }
            }
        }, Qt::QueuedConnection);
    }
    virtual QMenu *createMenu(QWidget *parent) override
    {
        auto menu = DBusMenuImporter::createMenu(parent);
        menu->setAttribute(Qt::WA_TranslucentBackground);
        auto pa = menu->palette();
        pa.setColor(QPalette::ColorRole::Window, Qt::transparent);
        menu->setPalette(pa);
        return menu;
    }

    virtual QIcon iconForName(const QString &name) override
    {
        if (DGuiApplicationHelper::instance()->themeType() == DGuiApplicationHelper::LightType) {
            QIcon darkIcon = QIcon::fromTheme(name + "-dark");
            if (!darkIcon.isNull())
                return darkIcon;
        }
        return QIcon::fromTheme(name);
    }
};

SniTrayProtocol::SniTrayProtocol(QObject *parent)
    : AbstractTrayProtocol(parent)
    , m_trayManager(new OrgKdeStatusNotifierWatcherInterface("org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher", QDBusConnection::sessionBus(), this))
{
    connect(m_trayManager, &OrgKdeStatusNotifierWatcherInterface::StatusNotifierItemRegistered, this, &SniTrayProtocol::registedItemChanged);
    connect(m_trayManager, &OrgKdeStatusNotifierWatcherInterface::StatusNotifierItemUnregistered, this, &SniTrayProtocol::registedItemChanged);
    QMetaObject::invokeMethod(this, &SniTrayProtocol::registedItemChanged, Qt::QueuedConnection);
}

SniTrayProtocol::~SniTrayProtocol()
{
    m_registedItem.clear();
}

void SniTrayProtocol::registedItemChanged()
{
    auto currentRegistedItems = m_trayManager->registeredStatusNotifierItems();

    if (currentRegistedItems == m_registedItem.keys()) {
        return;
    }

    // 处理新增的items：在子线程创建 Handler（init() 阻塞在此）
    for (const auto &currentRegistedItem : currentRegistedItems) {
        if (!m_registedItem.contains(currentRegistedItem) && !m_pendingItems.contains(currentRegistedItem)) {
            m_pendingItems.insert(currentRegistedItem);

            QThreadPool::globalInstance()->start([this, currentRegistedItem]() {
                auto pair = SniTrayProtocolHandler::serviceAndPath(currentRegistedItem);
                const uint pid = QDBusConnection::sessionBus().interface()->servicePid(pair.first).value();

                auto trayHandler = QSharedPointer<SniTrayProtocolHandler>(
                    new SniTrayProtocolHandler(currentRegistedItem));
                trayHandler->moveToThread(this->thread());

                QMetaObject::invokeMethod(this, [this, currentRegistedItem, pid, trayHandler]() {
                    if (!m_pendingItems.contains(currentRegistedItem)) {
                        return;  // item 已被取消，不添加
                    }
                    m_pendingItems.remove(currentRegistedItem);

                    m_item2Pid[currentRegistedItem] = pid;
                    if (registeredMap[pid] != SNI)
                        emit removeXEmbedItemByPid(pid);
                    registeredMap[pid] = SNI;
                    m_registedItem.insert(currentRegistedItem, trayHandler);
                    Q_EMIT AbstractTrayProtocol::trayCreated(trayHandler.get());
                }, Qt::QueuedConnection);
            });
        }
    }

    // 处理移除的items
    for (const auto &alreadyRegistedItem : m_registedItem.keys()) {
        if (!currentRegistedItems.contains(alreadyRegistedItem)) {
            if (auto value = m_registedItem.value(alreadyRegistedItem, nullptr)) {
                uint pid = m_item2Pid[alreadyRegistedItem];
                m_item2Pid.remove(alreadyRegistedItem);
                registeredMap.remove(pid);
                m_registedItem.remove(alreadyRegistedItem);
            }
        }
    }
    
    // 移除pending中但不在当前列表的items（取消异步创建）
    QSet<QString> toRemoveFromPending;
    for (const auto &pendingItem : m_pendingItems) {
        if (!currentRegistedItems.contains(pendingItem)) {
            toRemoveFromPending.insert(pendingItem);
        }
    }
    for (const auto &item : toRemoveFromPending) {
        m_pendingItems.remove(item);
    }
}

SniTrayProtocolHandler::SniTrayProtocolHandler(const QString &sniServicePath, QObject *parent)
    : AbstractTrayProtocolHandler(parent)
    , m_tooltip(nullptr)  // 延迟创建，在tooltip()方法中创建
    , m_ignoreFirstAttention(true)
    , m_dbusMenuImporter(nullptr)
{
    auto pair = serviceAndPath(sniServicePath);
    m_service = pair.first;
    // will get a unique dbus name (number like x.xxxx) and dbus path
    m_dbusUniqueName = pair.first.mid(1);
    m_sniInter = new StatusNotifierItem(pair.first, pair.second, QDBusConnection::sessionBus(), this);
    m_sniInter->setTimeout(2000);
    init();

    connect(m_sniInter, &StatusNotifierItem::NewIcon, this, [this] {
        if (m_sniInter->iconName().isEmpty())
            m_cachedIcon = dbusImageList2QIcon(m_sniInter->iconPixmap());
        Q_EMIT iconChanged();
    });
    connect(m_sniInter, &StatusNotifierItem::IconThemePathChanged, this, [this](const QString &path) {
        m_iconThemePath = path;
        Q_EMIT iconChanged();
    });
    connect(m_sniInter, &StatusNotifierItem::NewOverlayIcon, this, [this] {
        if (m_sniInter->overlayIconName().isEmpty())
            m_cachedOverlayIcon = dbusImageList2QIcon(m_sniInter->overlayIconPixmap());
        Q_EMIT overlayIconChanged();
    });
    connect(m_sniInter, &StatusNotifierItem::NewAttentionIcon, this, [this] {
        if (m_ignoreFirstAttention) {
            m_ignoreFirstAttention = false;
            return;
        }

        if (m_sniInter->attentionIconName().isEmpty())
            m_cachedAttentionIcon = dbusImageList2QIcon(m_sniInter->attentionIconPixmap());
        Q_EMIT attentionIconChanged();
    });

    connect(m_sniInter, &StatusNotifierItem::NewTitle, this, &SniTrayProtocolHandler::titleChanged);
    connect(m_sniInter, &StatusNotifierItem::NewStatus, this, &SniTrayProtocolHandler::statusChanged);
    connect(m_sniInter, &StatusNotifierItem::NewToolTip, this, &SniTrayProtocolHandler::tooltiChanged);
    connect(m_sniInter, &StatusNotifierItem::NewMenu, this, [this] {
        m_menuPath = m_sniInter->menu().path();
        if (m_dbusMenuImporter) {
            delete m_dbusMenuImporter;
            m_dbusMenuImporter = nullptr;
        }
    });
    connect(DGuiApplicationHelper::instance(), &DGuiApplicationHelper::themeTypeChanged, this, [this](DGuiApplicationHelper::ColorType themeType) {
        Q_UNUSED(themeType)
        if (auto menu = menuImporter()) {
            menu->updateMenu(true);
        }
    });
}

SniTrayProtocolHandler::~SniTrayProtocolHandler()
{
    if (m_tooltip) {
        delete m_tooltip;
        m_tooltip = nullptr;
    }

    UTIL->removeUniqueId(m_id);
}

void SniTrayProtocolHandler::init()
{
    generateId();
    // Some SNI clients omit IconThemePath. Cache the empty result too.
    m_iconThemePath = m_sniInter->iconThemePath();
    m_cachedIcon = dbusImageList2QIcon(m_sniInter->iconPixmap());
    m_cachedAttentionIcon = dbusImageList2QIcon(m_sniInter->attentionIconPixmap());
    m_cachedOverlayIcon = dbusImageList2QIcon(m_sniInter->overlayIconPixmap());
}

void SniTrayProtocolHandler::generateId()
{
    auto id = sniPfrefix + m_sniInter->id();
    m_id = UTIL->generateUniqueId(id);
}

DBusMenuImporter *SniTrayProtocolHandler::menuImporter() const
{
    if (!m_dbusMenuImporter) {
        auto that = const_cast<SniTrayProtocolHandler *>(this);
        if (that->m_menuPath.isEmpty()) {
            that->m_menuPath = m_sniInter->menu().path();
        }
        if (that->m_menuPath.isEmpty() || that->m_menuPath == QLatin1String("/NO_DBUSMENU")) {
            return nullptr;
        }
        that->m_dbusMenuImporter = new DBusMenu(m_service, m_menuPath, that);
    }
    return m_dbusMenuImporter;
}

uint32_t SniTrayProtocolHandler::windowId() const
{
    return m_sniInter->windowId();
}

QString SniTrayProtocolHandler::id() const
{
    return m_id;
}
    
QString SniTrayProtocolHandler::title() const
{
    return m_sniInter->title();
}

QString SniTrayProtocolHandler::status() const
{
    return m_sniInter->status();
}

QWidget* SniTrayProtocolHandler::tooltip() const
{
    // 延迟创建label，确保在主线程创建
    if (!m_tooltip) {
        const_cast<SniTrayProtocolHandler*>(this)->m_tooltip = new QLabel();
        m_tooltip->setForegroundRole(QPalette::BrightText);
        Dtk::Widget::DFontSizeManager::instance()->bind(m_tooltip, Dtk::Widget::DFontSizeManager::T8);
    }
    
    if (!m_sniInter->toolTip().title.isEmpty()) {
        m_tooltip->setText(m_sniInter->toolTip().title);
        return m_tooltip;
    }

    return nullptr;
}

QString SniTrayProtocolHandler::category() const
{
    return m_sniInter->category();
}

QIcon SniTrayProtocolHandler::overlayIcon() const
{
    auto iconName = m_sniInter->overlayIconName();
    if (!iconName.isEmpty()) {
        return QIcon::fromTheme(iconName);
    }

    return m_cachedOverlayIcon;
}

QIcon SniTrayProtocolHandler::attentionIcon() const
{
    auto iconName = m_sniInter->attentionIconName();
    if (!iconName.isEmpty()) {
        return QIcon::fromTheme(iconName);
    }

    return m_cachedAttentionIcon;
}

QIcon SniTrayProtocolHandler::icon() const
{
    const QString iconName = m_sniInter->iconName();
    QIcon resIcon;

    if (!iconName.isEmpty()) {
        resIcon = QIcon::fromTheme(iconName);
        if (!resIcon.isNull()) {
            return resIcon;
        }
    }

    if (!m_iconThemePath.isEmpty()) {
        resIcon = QIcon(m_iconThemePath + QDir::separator() + iconName);
        if (!resIcon.isNull()) {
            return resIcon;
        }
    }

    return m_cachedIcon;
}

bool SniTrayProtocolHandler::enabled() const
{
    return m_sniInter->isValid();
}

static QDBusPendingCall callDock(const QString &interface, const QString &method, const QVariantList &arguments)
{
    auto message = QDBusMessage::createMethodCall(QStringLiteral("org.deepin.ds.Dock"), QStringLiteral("/org/deepin/ds/Dock"), interface, method);
    message.setArguments(arguments);
    return QDBusConnection::sessionBus().asyncCall(message, 200);
}

// The position to report to the item for a click at pos in our window. Items use
// it to place a window of their own next to the icon, and only X11 clients can
// do that, so it is a position on the X screen. (0, 0) when it is not known.
QFuture<QPoint> SniTrayProtocolHandler::activationPosition(const QPoint &pos)
{
    auto promise = std::make_shared<QPromise<QPoint>>();
    promise->start();
    const auto finish = [promise](const QPoint &position) {
        promise->addResult(position);
        promise->finish();
        return promise->future();
    };

    // The dock reports (0, 0) for an item that is not visible.
    auto *win = window()->windowHandle();
    const QPoint origin = win ? Plugin::EmbedPlugin::get(win)->rawGlobalPos() : QPoint();
    if (origin.isNull())
        return finish({});

    // The dock reports physical pixels in an X11 session.
    if (qgetenv("XDG_SESSION_TYPE") != "wayland")
        return finish(origin + pos * win->devicePixelRatio());

    if (!UTIL->isXAvaliable())
        return finish({});

    const QPoint click = origin + pos;
    const QString dock = QStringLiteral("org.deepin.dde.Dock1");
    // The screens of the session, in logical coordinates. The plugins are Wayland
    // clients of the dock, so QScreen does not know them. A dock without the
    // property reports a wrong position for the items too.
    const QDBusPendingReply<QDBusVariant> desktop = callDock(QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"),
                                                             {dock, QStringLiteral("desktopGeometry")});
    // Where a window should start so that the dock and its popups do not cover it.
    const QDBusPendingReply<QPoint> outside = callDock(dock, QStringLiteral("trayWindowPosition"), {click.x(), click.y()});

    const auto update = [desktop, outside, click, finish, promise] {
        if (!desktop.isFinished() || !outside.isFinished() || promise->future().isFinished())
            return;
        const QRect geometry = desktop.isValid() ? qdbus_cast<QRect>(desktop.value().variant()) : QRect();
        finish(desktopToX11(outside.isValid() ? outside.value() : click, geometry,
                            UTIL->getX11WindowGeometry(UTIL->getRootWindow()).size()));
    };
    for (const QDBusPendingCall &call : {QDBusPendingCall(desktop), QDBusPendingCall(outside)}) {
        auto *watcher = new QDBusPendingCallWatcher(call, this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, update);
        connect(watcher, &QDBusPendingCallWatcher::finished, watcher, &QObject::deleteLater);
    }
    return promise->future();
}

bool SniTrayProtocolHandler::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == window()) {
        if (event->type() == QEvent::MouseButtonRelease) {
            QMouseEvent* mouseEvent = static_cast<QMouseEvent*>(event);
            if (mouseEvent->button() == Qt::LeftButton) {
                const auto position = activationPosition(mouseEvent->pos());
                const auto activate = [this, position] {
                    QFuture<QPoint>(position).then(this, [this](const QPoint &pos) {
                        m_sniInter->Activate(pos.x(), pos.y());
                    });
                };
                auto *activation = new XdgActivation(this);
                if (activation->isActive()) {
                    auto *win = window()->windowHandle();
                    if (!win) {
                        activation->deleteLater();
                        return false;
                    }

                    auto sniInter = m_sniInter;
                    connect(activation, &XdgActivation::tokenReady, this, [sniInter, activation, activate](const QString &token) {
                        if (!token.isEmpty()) {
                            sniInter->ProvideXdgActivationToken(token);
                        }
                        activate();
                        activation->deleteLater();
                    }, Qt::SingleShotConnection);
                    activation->requestToken(win);
                } else {
                    activate();
                    activation->deleteLater();
                }
            } else if (mouseEvent->button() == Qt::RightButton) {
                if (!menuImporter()) {
                    activationPosition(mouseEvent->pos()).then(this, [this](const QPoint &pos) {
                        m_sniInter->ContextMenu(pos.x(), pos.y());
                    });
                    return false;
                }

                auto menu = menuImporter()->menu();
                // SNI 懒加载应用（如 Snipaste）只有收到 AboutToShow 才填充菜单，因此主动调用 updateMenu() 触发一次 DBus AboutToShow
                menuImporter()->updateMenu(menu);
                menu->setFixedSize(menu->sizeHint());
                menu->winId();

                auto *win = window()->windowHandle();
                if (!win)
                    return false;

                auto plugin = Plugin::EmbedPlugin::get(win);
                auto geometry = plugin->pluginPos();
                auto pluginPopup = Plugin::PluginPopup::get(menu->windowHandle());
                pluginPopup->setPluginId("application-tray");
                pluginPopup->setItemKey(id());
                pluginPopup->setPopupType(Plugin::PluginPopup::PopupTypeMenu);
                const auto offset = mouseEvent->pos();
                pluginPopup->setX(geometry.x() + offset.x());
                pluginPopup->setY(geometry.y() + offset.y());
                menu->show();
            }
        }
    }

    return false;
}

QPair<QString, QString> SniTrayProtocolHandler::serviceAndPath(const QString &servicePath)
{
    QStringList list = servicePath.split("/");
    QPair<QString, QString> pair;
    pair.first = list.takeFirst();

    for (auto i : list) {
        pair.second.append("/");
        pair.second.append(i);
    }

    return pair;
}

QIcon SniTrayProtocolHandler::dbusImageList2QIcon(const DBusImageList &dbusImageList)
{
    QIcon res;
    if (dbusImageList.isEmpty() || dbusImageList.first().pixels.isEmpty())
        return res;

    DBusImageList copy = dbusImageList;
    for (auto &image : copy) {
        if (QSysInfo::ByteOrder == QSysInfo::LittleEndian) {
            quint32 *pixels = reinterpret_cast<quint32 *>(image.pixels.data());
            for (int i = 0; i < image.pixels.size() / 4; i++)
                pixels[i] = qFromBigEndian(pixels[i]);
        }

        QImage qimage(reinterpret_cast<const uchar *>(image.pixels.constData()), image.width, image.height, QImage::Format_ARGB32);
        res.addPixmap(QPixmap::fromImage(qimage));
    }

    return res;
}


}
