// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

// 任务栏时尚模式邮件卡片（MVP）：
//   - 图标右上角红色未读数角标（>99 显示 99+），同步异常时右下角警告角标；
//   - 正文展示最新未读邮件主题与发件人；无未读/异常时展示对应状态文案；
//   - 任务栏高度较低（卡片高度 < 34，即 dock 拖到最低时的 31px）时退化为单行主信息；
//   - 单击打开统信邮箱；hover 不改变卡片内容（由卡片框架绘制通用边框）。

import QtQuick 2.15
import QtQuick.Layouts 1.15
import org.deepin.dtk 1.0 as D

Item {
    id: root
    Accessible.id: "MailCard"
    Accessible.role: Accessible.Pane

    implicitWidth: 200
    implicitHeight: 40

    // ── 主题 ──
    readonly property bool dark: D.DTK.themeType === D.ApplicationHelper.DarkType
    readonly property color colorText: dark ? Qt.rgba(1, 1, 1, 0.96) : Qt.rgba(0, 0, 0, 0.92)
    readonly property color colorSecondary: dark ? Qt.rgba(1, 1, 1, 0.68) : Qt.rgba(0, 0, 0, 0.58)
    readonly property color colorBadge: "#FA3C3C"
    readonly property color colorWarn: "#FF9500"

    // ── 控制器状态 ──
    readonly property bool configured: mailController.mailConfigured
    // 已配置账号但查询失败/服务异常 → 同步异常态
    readonly property bool abnormal: configured && !mailController.unreadCountValid
    readonly property bool hasUnread: configured && !abnormal && mailController.unreadCount > 0
    readonly property int unreadCount: mailController.unreadCount
    readonly property string badgeText: unreadCount > 99 ? "99+" : unreadCount.toString()

    // ── 布局度量：图标与边距对齐 media 卡片口径 ──
    // dock 最小 dockSize=37 → 卡片最小 31px，阈值需覆盖 31 才能切单行
    readonly property bool compact: height > 0 && height < 34
    // 先算内容区（上下各内缩 16%、最少 4px），图标取内容区 86%，范围 22-34px
    readonly property int contentHeight: {
        const cardHeight = Math.max(30, height)
        const inset = Math.max(4, Math.round(cardHeight * 0.16))
        return Math.max(24, cardHeight - inset * 2)
    }
    readonly property int iconSize: Math.max(22, Math.min(34, Math.round(contentHeight * 0.86)))
    // 左边距跟随图标的垂直留白（同 media），封顶 8px
    readonly property int sideMargin: Math.max(0, Math.min(8, Math.floor((height - iconSize) / 2)))
    // 行高约 1.5×字号+1px，两行超出卡片会被裁掉，故按可用高度反推字号
    readonly property int textAreaHeight: Math.max(0, height - 4)
    readonly property int textSizeBudget: Math.max(0, Math.floor((textAreaHeight - 1) / 1.5))
    readonly property int mainSize: compact ? Math.max(10, Math.min(13, Math.round(height * 0.45)))
                                            : Math.max(9, Math.min(14, Math.min(Math.round(height * 0.33),
                                                                                Math.floor(textSizeBudget * 0.6))))
    readonly property int subSize: Math.max(8, Math.min(12, Math.min(Math.round(height * 0.27),
                                                                      textSizeBudget - mainSize)))

    // ── 文案组装（外部邮件文本已在控制器侧清洗，这里仅按状态选择） ──
    readonly property string mainText: {
        if (abnormal)
            return qsTr("Mail sync error", "MailCard")
        if (!configured)
            return qsTr("UOS Mail", "MailCard")
        if (hasUnread) {
            const subject = mailController.latestSubject
            return subject !== "" ? subject : qsTr("(No subject)", "MailCard")
        }
        return compact ? qsTr("No unread mail", "MailCard")
                       : qsTr("UOS Mail", "MailCard")
    }
    readonly property string subText: {
        if (compact)
            return ""
        if (abnormal)
            return qsTr("Account needs re-verification", "MailCard")
        if (!configured)
            return qsTr("Mail info unavailable", "MailCard")
        if (hasUnread)
            return mailController.latestSender
        return qsTr("No unread mail", "MailCard")
    }

    RowLayout {
        anchors.left: parent.left
        // 与 media 卡片一致：左边距跟随图标垂直留白，不再写死 5px
        anchors.leftMargin: root.sideMargin
        anchors.right: parent.right
        anchors.rightMargin: 8
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        // 文本块可贴近边饰带，图标由 Layout 自行垂直居中
        anchors.topMargin: 2
        anchors.bottomMargin: 2
        // 未读角标向右溢出 6px，间距需预留否则会压到主题文字
        spacing: 8

        // 图标 + 角标
        Item {
            Layout.preferredWidth: root.iconSize
            Layout.preferredHeight: root.iconSize
            Layout.minimumWidth: root.iconSize
            Layout.alignment: Qt.AlignVCenter

            D.DciIcon {
                anchors.fill: parent
                name: "deepin-mail"
                sourceSize: Qt.size(root.iconSize, root.iconSize)
                palette: D.DTK.makeIconPalette(root.palette)
                theme: root.dark ? D.ApplicationHelper.DarkType : D.ApplicationHelper.LightType
            }

            // 红色未读数角标（右上角）
            Rectangle {
                id: unreadBadge
                visible: root.hasUnread
                readonly property int badgeHeight: Math.max(13, Math.round(root.iconSize * 0.45))
                width: Math.max(badgeHeight, badgeLabel.implicitWidth + 8)
                height: badgeHeight
                radius: height / 2
                color: root.colorBadge
                anchors.right: parent.right
                // 胶囊始终向右偏移，减少对邮箱图标的遮挡
                anchors.rightMargin: -6
                anchors.top: parent.top
                anchors.topMargin: 1

                Text {
                    id: badgeLabel
                    anchors.centerIn: parent
                    text: root.badgeText
                    color: "#FFFFFF"
                    font.pixelSize: Math.max(8, Math.round(parent.height * 0.62))
                    font.weight: Font.DemiBold
                    renderType: Text.NativeRendering
                }
            }

            // 同步异常警告角标（右下角）
            Rectangle {
                visible: root.abnormal
                width: Math.max(11, Math.round(root.iconSize * 0.4))
                height: width
                radius: height / 2
                color: root.colorWarn
                anchors.right: parent.right
                anchors.rightMargin: -2
                anchors.bottom: parent.bottom
                anchors.bottomMargin: -2

                Text {
                    anchors.centerIn: parent
                    text: "!"
                    color: "#FFFFFF"
                    font.pixelSize: Math.max(8, Math.round(parent.height * 0.72))
                    font.weight: Font.Bold
                    renderType: Text.NativeRendering
                }
            }
        }

        // 双行文本（紧凑态仅主信息单行）
        ColumnLayout {
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignVCenter
            spacing: 1

            Text {
                text: root.mainText
                color: root.colorText
                font.pixelSize: root.mainSize
                font.weight: Font.DemiBold
                renderType: Text.NativeRendering
                textFormat: Text.PlainText
                elide: Text.ElideRight
                Layout.fillWidth: true
            }

            Text {
                visible: root.subText !== ""
                text: root.subText
                color: root.colorSecondary
                font.pixelSize: root.subSize
                renderType: Text.NativeRendering
                textFormat: Text.PlainText
                elide: Text.ElideRight
                Layout.fillWidth: true
            }
        }
    }

    MouseArea {
        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        onClicked: mailController.openMailClient()
    }
}
