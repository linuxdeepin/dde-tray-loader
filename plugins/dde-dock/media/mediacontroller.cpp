// SPDX-FileCopyrightText: 2019 - 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: LGPL-3.0-or-later

#include "mediacontroller.h"
#include "mediamonitor.h"
#include "mediamodel.h"
#include <qdbusinterface.h>

#include <DDesktopEntry>
#include <DGuiApplicationHelper>
#include <DIconTheme>
#include <DPlatformTheme>

#include <QDBusPendingReply>
#include <QDBusPendingCallWatcher>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>

namespace {

QString metadataText(const QVariant &value)
{
    if (value.canConvert<QStringList>()) {
        return value.toStringList().join(QStringLiteral(", "));
    }

    if (value.metaType().id() == QMetaType::QVariantList) {
        QStringList parts;
        const auto values = value.toList();
        for (const auto &item : values) {
            const QString text = item.toString();
            if (!text.isEmpty()) {
                parts.append(text);
            }
        }
        return parts.join(QStringLiteral(", "));
    }

    return value.toString();
}

QString playerIdentity(const QString &service)
{
    QString fallback = service;
    fallback.remove(QStringLiteral("org.mpris.MediaPlayer2."));
    return fallback;
}

struct DesktopAppInfo {
    QString name;
    QString icon;
};

QString findDesktopFile(const QDir &directory, const QString &desktopId)
{
    const QString path = directory.filePath(desktopId);
    if (QFileInfo(path).isFile()) {
        return path;
    }

    // A desktop file ID uses hyphens in place of subdirectory separators.
    for (auto separator = desktopId.indexOf(QLatin1Char('-')); separator >= 0;
         separator = desktopId.indexOf(QLatin1Char('-'), separator + 1)) {
        const QString prefix = desktopId.left(separator);
        if (prefix.isEmpty() || prefix == QStringLiteral(".") || prefix == QStringLiteral("..")) {
            continue;
        }
        const QString subdirectory = directory.filePath(prefix);
        if (QFileInfo(subdirectory).isDir()) {
            const QString match = findDesktopFile(QDir(subdirectory), desktopId.mid(separator + 1));
            if (!match.isEmpty()) {
                return match;
            }
        }
    }
    return {};
}

DesktopAppInfo desktopAppInfo(QString desktopEntry)
{
    if (desktopEntry.isEmpty() || desktopEntry.contains(QLatin1Char('/'))) {
        return {};
    }

    if (!desktopEntry.endsWith(QStringLiteral(".desktop"))) {
        desktopEntry += QStringLiteral(".desktop");
    }
    const auto dataDirs = QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation);
    for (const auto &dataDir : dataDirs) {
        const QString path = findDesktopFile(QDir(dataDir + QStringLiteral("/applications")), desktopEntry);
        if (!path.isEmpty()) {
            const Dtk::Core::DDesktopEntry entry(path);
            if (entry.stringValue(QStringLiteral("Hidden")) == QStringLiteral("true")) {
                return {};
            }
            QString name = entry.name();
            return {Dtk::Core::DDesktopEntry::unescape(name), entry.stringValue(QStringLiteral("Icon"))};
        }
    }
    return {};
}

DesktopAppInfo playerDesktopInfo(const QString &desktopEntry, const QString &service)
{
    // Some players use CamelCase in their bus names and hyphens in desktop IDs.
    static const QRegularExpression wordBoundary(QStringLiteral("(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])"));
    const QString serviceId = playerIdentity(service);
    QString normalizedId = serviceId;
    normalizedId.replace(wordBoundary, QStringLiteral("-"));
    QStringList candidates{desktopEntry, serviceId, normalizedId.toLower()};
    candidates.removeDuplicates();

    for (const auto &desktopId : candidates) {
        const auto info = desktopAppInfo(desktopId);
        if (!info.name.isEmpty() || !info.icon.isEmpty()) {
            return info;
        }
    }
    return {};
}

QDBusPendingCall requestPlayerProperty(DBusMediaPlayer2 *player, const QString &property)
{
    auto request = QDBusMessage::createMethodCall(player->service(), player->path(),
        QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"));
    request << QStringLiteral("org.mpris.MediaPlayer2") << property;
    return player->connection().asyncCall(request);
}

// CanGoNext/CanGoPrevious 是 MPRIS Player 接口的必备属性，但个别播放器没有实现，
// 读取结果是无效值。这种情况按“可以切换”处理，否则卡片上的切换按钮会一直置灰、
// 完全没法切歌；快捷面板里的切歌按钮也是始终可点的。
bool trackSwitchAllowed(QDBusAbstractInterface *player, const char *property)
{
    const QVariant value = player->property(property);
    return value.isValid() ? value.toBool() : true;
}

}

MediaController::MediaController()
    : m_mediaPlayer2(nullptr)
    , m_mediaMonitor(new MediaMonitor(this))
{
    connect(m_mediaMonitor, &MediaMonitor::mediaAcquired, this, &MediaController::loadMediaPath);
    connect(m_mediaMonitor, &MediaMonitor::mediaLost, this, &MediaController::removeMediaPath);
    connect(Dtk::Gui::DGuiApplicationHelper::instance()->applicationTheme(),
            &Dtk::Gui::DPlatformTheme::iconThemeNameChanged, this, &MediaController::appIconChanged);
    m_mediaMonitor->init();
}

void MediaController::loadMediaPath(const QString &path)
{
    QDBusInterface propertiesInter(path,
                                   QStringLiteral("/org/mpris/MediaPlayer2"),
                                   QStringLiteral("org.freedesktop.DBus.Properties"),
                                   QDBusConnection::sessionBus());
    const QDBusPendingCall asyncCall = propertiesInter.asyncCall(QStringLiteral("Get"),
                                                                 QStringLiteral("org.mpris.MediaPlayer2"),
                                                                 QStringLiteral("CanShowInUI"));
    auto *watcher = new QDBusPendingCallWatcher(asyncCall, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, path](QDBusPendingCallWatcher *watcher) {
        const QDBusPendingReply<QDBusVariant> reply = *watcher;
        watcher->deleteLater();

        const bool showInUI = reply.isError() ? true : reply.value().variant().toBool();
        if (showInUI) {
            finishLoadMediaPath(path);
        }
    });
}

void MediaController::finishLoadMediaPath(const QString &path)
{
    DBusMediaPlayer2 *newMediaPlayer = new DBusMediaPlayer2(path, "/org/mpris/MediaPlayer2", QDBusConnection::sessionBus(), this);

    const bool wasEmpty = !m_mediaPlayer2;
    m_path = path;
    MediaModel::ref().setPath(path);
    // Use the service name while the display name is being resolved.
    m_appName = playerIdentity(path);

    // save paths
    if (!m_mediaPaths.contains(path))
        m_mediaPaths.append(path);

    if (m_mediaPlayer2)
        m_mediaPlayer2->deleteLater();

    m_mediaPlayer2 = newMediaPlayer;
    setAppIcon({});
    fetchPlayerInfo(newMediaPlayer);

    connect(m_mediaPlayer2, &DBusMediaPlayer2::MetadataChanged, this, &MediaController::onMetaDataChanged);
    connect(m_mediaPlayer2, &DBusMediaPlayer2::PlaybackStatusChanged, this, &MediaController::onPlaybackStatusChanged);
    connect(m_mediaPlayer2, &DBusMediaPlayer2::CanControlChanged, &MediaModel::ref(), &MediaModel::onCanControlChanged);
    connect(m_mediaPlayer2, &DBusMediaPlayer2::CanGoNextChanged, this, [this] {
        Q_EMIT canGoNextChanged(canGoNext());
    });
    connect(m_mediaPlayer2, &DBusMediaPlayer2::CanGoPreviousChanged, this, [this] {
        Q_EMIT canGoPreviousChanged(canGoPrevious());
    });
    connect(m_mediaPlayer2, &DBusMediaPlayer2::CanControlChanged, this, [this] {
        Q_EMIT canTogglePlaybackChanged(canTogglePlayback());
    });
    connect(m_mediaPlayer2, &DBusMediaPlayer2::CanPlayChanged, this, [this] {
        Q_EMIT canTogglePlaybackChanged(canTogglePlayback());
    });
    connect(m_mediaPlayer2, &DBusMediaPlayer2::CanPauseChanged, this, [this] {
        Q_EMIT canTogglePlaybackChanged(canTogglePlayback());
    });

    syncPlayerProperties();
    onMetaDataChanged();
    onPlaybackStatusChanged();

    if (wasEmpty)
        Q_EMIT mediaAcquired();
}

void MediaController::fetchPlayerInfo(DBusMediaPlayer2 *player)
{
    // Resolve the app name and icon when selecting a player.
    auto *watcher = new QDBusPendingCallWatcher(requestPlayerProperty(player, QStringLiteral("DesktopEntry")), player);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, player](QDBusPendingCallWatcher *watcher) {
        const QDBusPendingReply<QDBusVariant> reply = *watcher;
        watcher->deleteLater();

        if (player != m_mediaPlayer2) {
            return;
        }

        const QString desktopEntry = reply.isError() ? QString() : reply.value().variant().toString();
        const auto desktop = playerDesktopInfo(desktopEntry, player->service());
        setAppIcon(desktop.icon);
        if (desktop.name.isEmpty()) {
            fetchPlayerIdentity(player);
        } else if (desktop.name != m_appName) {
            m_appName = desktop.name;
            Q_EMIT mediaInfoChanged();
        }
    });
}

void MediaController::fetchPlayerIdentity(DBusMediaPlayer2 *player)
{
    auto *watcher = new QDBusPendingCallWatcher(requestPlayerProperty(player, QStringLiteral("Identity")), player);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, player](QDBusPendingCallWatcher *watcher) {
        const QDBusPendingReply<QDBusVariant> reply = *watcher;
        watcher->deleteLater();

        if (player != m_mediaPlayer2 || reply.isError()) {
            return;
        }

        const QString identity = reply.value().variant().toString();
        if (!identity.isEmpty() && identity != m_appName) {
            m_appName = identity;
            Q_EMIT mediaInfoChanged();
        }
    });
}

void MediaController::onMetaDataChanged()
{
    if (!m_mediaPlayer2) return;

    const auto &meta = m_mediaPlayer2->metadata();
    MediaModel::MediaInfo info;
    info.title = metadataText(meta.value("xesam:title"));
    info.artist = metadataText(meta.value("xesam:artist"));
    const QString artSource = meta.value("mpris:artUrl").toString();

    const QString artPath = QUrl(artSource).toLocalFile();
    if (!artPath.isEmpty()) {
        QImageReader reader(artPath);
        reader.setScaledSize(QSize(32, 32));
        info.pixmap = QPixmap::fromImage(reader.read());
    }
    MediaModel::ref().setMediaInfo(info);
    Q_EMIT mediaInfoChanged();

    // 切歌后能否继续上一首/下一首会变化，而部分播放器只上报 Metadata，
    // 不会单独上报 CanGoNext/CanGoPrevious，这里主动刷新一次，
    // 避免按钮的置灰状态停留在上一首歌的状态上。
    syncPlayerProperties();
}

void MediaController::onPlaybackStatusChanged()
{
    if (!m_mediaPlayer2)
        return;
    const QString &stat = m_mediaPlayer2->playbackStatus();
    const bool playing = stat == "Playing";
    MediaModel::ref().setPlayState(playing);
    Q_EMIT playingChanged(playing);
}

void MediaController::removeMediaPath(const QString &path)
{
    m_mediaPaths.removeOne(path);

    if (m_path != path || !m_mediaPlayer2)
        return;

    if (!m_mediaPaths.isEmpty()) {
         loadMediaPath(m_mediaPaths.last());
         return;
    }

    m_mediaPlayer2->deleteLater();
    m_mediaPlayer2 = nullptr;
    m_path.clear();
    MediaModel::ref().setPath(QString());
    MediaModel::ref().setMediaInfo(MediaModel::MediaInfo());
    MediaModel::ref().setPlayState(false);
    MediaModel::ref().onCanControlChanged(false);
    clearCardState();

    Q_EMIT mediaLosted();
}

void MediaController::next()
{
    if (m_mediaPlayer2) {
        m_mediaPlayer2->Next();
    }
}

void MediaController::previous()
{
    if (m_mediaPlayer2) {
        m_mediaPlayer2->Previous();
    }
}

void MediaController::togglePlayback()
{
    if (m_mediaPlayer2) {
        m_mediaPlayer2->PlayPause();
    }
}

void MediaController::raise()
{
    if (!m_path.isEmpty()) {
        QDBusInterface inter(m_path, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2", QDBusConnection::sessionBus());
        inter.asyncCall("Raise");
    }
}

void MediaController::pause()
{
    if (m_mediaPlayer2) {
        m_mediaPlayer2->Pause();
    }
}

void MediaController::play()
{
    if (m_mediaPlayer2) {
        m_mediaPlayer2->Play();
    }
}

bool MediaController::isWorking() const
{
    return m_mediaPlayer2 != nullptr;
}

void MediaController::syncPlayerProperties()
{
    if (m_mediaPlayer2) {
        MediaModel::ref().onCanControlChanged(m_mediaPlayer2->canControl());
    }

    Q_EMIT canGoNextChanged(canGoNext());
    Q_EMIT canGoPreviousChanged(canGoPrevious());
    Q_EMIT canTogglePlaybackChanged(canTogglePlayback());
}

bool MediaController::playing() const
{
    return m_mediaPlayer2 && m_mediaPlayer2->playbackStatus() == QStringLiteral("Playing");
}

bool MediaController::canGoNext() const
{
    return m_mediaPlayer2 && trackSwitchAllowed(m_mediaPlayer2, "CanGoNext");
}

bool MediaController::canGoPrevious() const
{
    return m_mediaPlayer2 && trackSwitchAllowed(m_mediaPlayer2, "CanGoPrevious");
}

bool MediaController::canTogglePlayback() const
{
    return m_mediaPlayer2
        && m_mediaPlayer2->canControl()
        && (m_mediaPlayer2->canPlay() || m_mediaPlayer2->canPause());
}

QString MediaController::titleText() const
{
    if (!m_mediaPlayer2) {
        return tr("Music");
    }

    const auto metadata = m_mediaPlayer2->metadata();
    const QString title = metadataText(metadata.value("xesam:title"));
    if (!title.isEmpty()) {
        return title;
    }

    const QString artist = metadataText(metadata.value("xesam:artist"));
    if (!artist.isEmpty()) {
        return artist;
    }

    return tr("Music");
}

QString MediaController::subtitleText() const
{
    if (m_mediaPlayer2) {
        const auto metadata = m_mediaPlayer2->metadata();
        const QString title = metadataText(metadata.value("xesam:title"));
        const QString artist = metadataText(metadata.value("xesam:artist"));
        if (!artist.isEmpty() && artist != title) {
            return artist;
        }
    }

    return m_appName;
}

QString MediaController::appName() const
{
    return m_appName;
}

QString MediaController::appIcon() const
{
    if (m_appIcon.startsWith(QLatin1Char('/'))) {
        return QUrl::fromLocalFile(m_appIcon).toString(QUrl::FullyEncoded);
    }
    if (m_appIcon.isEmpty() || m_appIcon.contains(QLatin1Char('/')) || m_appIcon.contains(QLatin1Char(':'))
        || Dtk::Gui::DIconTheme::findQIcon(m_appIcon).isNull()) {
        return {};
    }
    return m_appIcon;
}

void MediaController::setAppIcon(const QString &icon)
{
    if (m_appIcon != icon) {
        m_appIcon = icon;
        Q_EMIT appIconChanged();
    }
}

QString MediaController::artSource() const
{
    if (!m_mediaPlayer2) {
        return QString();
    }

    const QString url = m_mediaPlayer2->metadata().value("mpris:artUrl").toString();
    const QUrl parsedUrl(url);

    // 安全校验：仅允许本地文件协议，防止通过 QML Image 组件发起 SSRF 攻击
    if (parsedUrl.isValid() && parsedUrl.isLocalFile()) {
        return url;
    }

    return QString();
}

bool MediaController::hasArt() const
{
    return !artSource().isEmpty();
}

void MediaController::clearCardState()
{
    m_appName.clear();
    setAppIcon({});
    Q_EMIT mediaInfoChanged();
    Q_EMIT playingChanged(false);
    syncPlayerProperties();
}
