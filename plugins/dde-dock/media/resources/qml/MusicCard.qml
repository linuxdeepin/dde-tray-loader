// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Window 2.15
import Qt5Compat.GraphicalEffects
import org.deepin.dtk 1.0 as D

Item {
    id: root
    Accessible.id: "MusicCard"

    Accessible.name: qsTr("Music Card")
    Accessible.role: Accessible.Pane

    implicitWidth: 190
    implicitHeight: 40

    readonly property bool dark: D.DTK.themeType === D.ApplicationHelper.DarkType
    // 任务栏按“任务栏高度 - 上边距 - 下边距”设置卡片 surface 的高度，
    // 所以这里的高度就是卡片区域实际可用的高度。
    readonly property int availableHeight: height > 0 ? height : implicitHeight
    // Use the actual font metrics: two lines can exceed a fixed height even
    // with the same pixel size, depending on the system font and track text.
    readonly property bool singleLineText: availableHeight < titleLabel.implicitHeight
        + subtitleLabel.implicitHeight + infoColumn.spacing
    readonly property int contentHeight: {
        const cardHeight = Math.max(30, availableHeight)
        const verticalInset = Math.max(4, Math.round(cardHeight * 0.16))
        return Math.max(24, cardHeight - verticalInset * 2)
    }
    readonly property int artworkSize: Math.max(22, Math.min(34, Math.round(contentHeight * 0.86)))
    // 最小任务栏的卡片只有 25px 高，按钮及其悬停背景必须完整落在 surface 内。
    readonly property int buttonSize: Math.min(availableHeight, Math.max(26, Math.min(30, contentHeight)))
    readonly property int buttonSpacing: Math.max(3, Math.round(contentHeight * 0.07))
    readonly property int animationDuration: 100
    property real hoverProgress: hoverHandler.hovered ? 1 : 0

    Behavior on hoverProgress {
        NumberAnimation {
            duration: root.animationDuration + 70
            easing.type: Easing.OutCubic
        }
    }

    HoverHandler {
        id: hoverHandler
    }

    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton
        onClicked: mediaController.raise()
    }

    component MusicActionButton: Item {
        id: button
        Accessible.id: "MusicActionButton"

        property string iconName
        property int layoutIndex
        property int hoverDelay
        property real revealProgress: hoverHandler.hovered ? 1 : 0
        readonly property bool interactive: enabled && revealProgress > 0.55

        signal clicked()

        implicitWidth: root.buttonSize
        implicitHeight: root.buttonSize
        x: {
            const collapsedX = (parent.width - width) / 2
            const expandedX = layoutIndex * (root.buttonSize + root.buttonSpacing)
            return collapsedX + (expandedX - collapsedX) * revealProgress
        }
        scale: 0.7 + revealProgress * 0.3
        opacity: revealProgress

        Behavior on revealProgress {
            SequentialAnimation {
                PauseAnimation {
                    duration: hoverHandler.hovered ? button.hoverDelay : 0
                }
                NumberAnimation {
                    duration: hoverHandler.hovered ? root.animationDuration + 110 : root.animationDuration
                    easing.type: Easing.OutCubic
                }
            }
        }

        HoverHandler {
            id: buttonHoverHandler
            enabled: button.interactive
        }

        Rectangle {
            anchors.fill: parent
            radius: width / 2
            color: root.dark ? Qt.rgba(1, 1, 1, 0.12) : Qt.rgba(0, 0, 0, 0.08)
            opacity: buttonHoverHandler.hovered ? button.revealProgress : 0

            Behavior on opacity {
                NumberAnimation {
                    duration: root.animationDuration
                    easing.type: Easing.OutCubic
                }
            }
        }

        D.DciIcon {
            anchors.centerIn: parent
            width: 16
            height: 16
            name: button.iconName
            theme: root.dark ? D.ApplicationHelper.DarkType : D.ApplicationHelper.LightType
            palette.foreground: root.dark ? "white" : "black"

            sourceSize: Qt.size(width, height)
            fillMode: Image.PreserveAspectFit
            smooth: true
            opacity: button.enabled ? 1 : 0.38
        }

        MouseArea {
            anchors.fill: parent
            enabled: button.interactive
            hoverEnabled: true
            cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
            onClicked: button.clicked()
        }
    }

    Item {
        anchors.fill: parent

        Item {
            id: artworkSlot

            // 左边距与上下边距一致，最大为 8px。
            anchors.top: parent.top
            anchors.topMargin: (parent.height - height) / 2
            anchors.left: parent.left
            anchors.leftMargin: Math.max(0, Math.min(8, anchors.topMargin))
            width: root.artworkSize
            height: width

            Rectangle {
                id: artworkFrame

                anchors.centerIn: parent
                width: root.artworkSize
                height: root.artworkSize
                radius: 4
                color: root.dark ? Qt.rgba(1, 1, 1, 0.08) : Qt.rgba(0, 0, 0, 0.06)
                visible: mediaController.hasArt && artworkImage.status === Image.Ready
            }

            Loader {
                anchors.fill: artworkFrame
                active: !artworkFrame.visible && !playerIconLoader.visible
                sourceComponent: Image {
                    source: "qrc:/deepin-music.svg"
                    sourceSize: Qt.size(width, height)
                    fillMode: Image.PreserveAspectFit
                    smooth: true
                }
            }

            Loader {
                id: playerIconLoader

                anchors.fill: artworkFrame
                active: !artworkFrame.visible && mediaController.appIcon.length > 0
                visible: active && item !== null && item.status === Image.Ready
                sourceComponent: D.QtIcon {
                    name: mediaController.appIcon
                    sourceSize: Qt.size(width, height)
                    fillMode: Image.PreserveAspectFit
                    smooth: true
                }
            }

            Image {
                id: artworkImage

                anchors.fill: artworkFrame
                visible: false
                source: mediaController.artSource
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                cache: false
                sourceSize: {
                    const pixelSize = Math.round(40 * Math.max(1, Screen.devicePixelRatio))
                    return Qt.size(pixelSize, pixelSize)
                }
                mipmap: true
                smooth: true
            }

            Rectangle {
                id: artworkMask

                anchors.fill: artworkFrame
                radius: 4
                visible: false
            }

            OpacityMask {
                anchors.fill: artworkFrame
                source: artworkImage
                maskSource: artworkMask
                visible: artworkFrame.visible
                cached: false
            }

            Rectangle {
                anchors.fill: artworkFrame
                radius: 4
                color: "transparent"
                border.width: 1
                border.color: Qt.rgba(0, 0, 0, 0.2)
                visible: artworkFrame.visible
            }
        }

        Item {
            anchors.left: artworkSlot.right
            anchors.leftMargin: 4
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            clip: true

            Column {
                id: infoColumn

                width: parent.width
                spacing: 1
                opacity: 1 - root.hoverProgress
                // Keep glyphs at their rendered size and on whole pixels while
                // resizing or fading them out for the playback controls.
                x: Math.round(-10 * root.hoverProgress)
                y: Math.round((parent.height - height) / 2)
                visible: opacity > 0.01

                Text {
                    id: titleLabel

                    width: parent.width
                    text: mediaController.titleText
                    color: root.dark ? Qt.rgba(1, 1, 1, 0.96) : Qt.rgba(0, 0, 0, 0.92)
                    font.pixelSize: Math.max(11, Math.min(16, Math.round(root.contentHeight * 0.4)))
                    renderType: Text.QtRendering
                    elide: Text.ElideRight
                }

                Text {
                    id: subtitleLabel

                    width: parent.width
                    text: mediaController.subtitleText
                    color: root.dark ? Qt.rgba(1, 1, 1, 0.68) : Qt.rgba(0, 0, 0, 0.58)
                    font.pixelSize: Math.max(9, Math.min(14, Math.round(root.contentHeight * 0.24)))
                    renderType: Text.QtRendering
                    elide: Text.ElideRight
                    visible: !root.singleLineText && text.length > 0
                }
            }

            Item {
                id: controls

                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                width: root.buttonSize * 3 + root.buttonSpacing * 2
                height: root.buttonSize

                MusicActionButton {
                    layoutIndex: 0
                    hoverDelay: 24
                    iconName: "dock-music-previous"
                    enabled: mediaController.canGoPrevious
                    onClicked: mediaController.previous()
                }

                MusicActionButton {
                    layoutIndex: 1
                    iconName: mediaController.playing ? "dock-music-paused" : "dock-music-start"
                    enabled: mediaController.canTogglePlayback
                    onClicked: mediaController.togglePlayback()
                }

                MusicActionButton {
                    layoutIndex: 2
                    hoverDelay: 48
                    iconName: "dock-music-next"
                    enabled: mediaController.canGoNext
                    onClicked: mediaController.next()
                }
            }
        }
    }
}
