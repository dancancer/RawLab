import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "agentTakeoverBanner"

    required property var controller
    readonly property var agent: controller ? controller.agent : null
    readonly property bool isActiveTakeover: agent && agent.takeoverActive
    readonly property bool isRecentBanner: agent && !agent.takeoverActive && agent.recentBannerVisible

    visible: isActiveTakeover || isRecentBanner
    implicitHeight: 38
    implicitWidth: Math.min(720, bannerRow.implicitWidth + 24)
    radius: 7
    color: isActiveTakeover ? "#eb2d2416" : "#eb1f2a2d"
    border.width: 1
    border.color: isActiveTakeover ? "#e5a93c" : "#4ea8a8"

    RowLayout {
        id: bannerRow
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 10
        spacing: 10

        Rectangle {
            width: 8
            height: 8
            radius: 4
            color: root.isActiveTakeover ? "#f2ce48" : "#5ad1c4"
            Layout.alignment: Qt.AlignVCenter
        }

        Text {
            objectName: "agentTakeoverBannerTitle"
            text: root.isActiveTakeover
                  ? (root.controller.trKey("Agent 正在接管窗口") + " · " + (root.agent ? root.agent.activeSourceLabel : ""))
                  : root.controller.trKey("Agent 已完成调色")
            color: root.isActiveTakeover ? "#f7da6e" : "#aeece5"
            font.pixelSize: 12
            font.weight: Font.DemiBold
            verticalAlignment: Text.AlignVCenter
        }

        Text {
            objectName: "agentTakeoverBannerDetail"
            Layout.maximumWidth: 260
            text: root.isActiveTakeover
                  ? ((root.agent && root.agent.lastStepSummary.length > 0)
                     ? root.agent.lastStepSummary
                     : root.controller.trKey("调色面板已锁定"))
                  : (root.agent ? root.agent.recentSummary : "")
            color: "#e6e7ec"
            font.pixelSize: 11
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
            // 说明原因的整句话放不下时悬停看全文
            HoverHandler { id: detailHover }
            ToolTip.visible: detailHover.hovered && truncated
            ToolTip.text: text
        }

        Button {
            id: stopBtn
            objectName: "stopAgentTakeoverButton"
            visible: root.isActiveTakeover
            implicitHeight: 26
            leftPadding: 10
            rightPadding: 10
            focusPolicy: Qt.NoFocus
            onClicked: if (root.agent) root.agent.stopActiveTakeover()

            contentItem: Text {
                text: root.controller.trKey("停止接管")
                color: "#ffffff"
                font.pixelSize: 11
                font.weight: Font.DemiBold
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 4
                color: stopBtn.hovered ? "#d94f4f" : "#c03f3f"
                border.width: 1
                border.color: "#f08585"
            }
        }

        Button {
            id: restoreBtn
            objectName: "restoreAgentBaselineButton"
            visible: root.isRecentBanner
            implicitHeight: 26
            leftPadding: 10
            rightPadding: 10
            focusPolicy: Qt.NoFocus
            onClicked: if (root.agent) root.agent.restoreBeforeAgentEdit()

            contentItem: Text {
                text: root.controller.trKey("恢复接管前基准")
                color: "#1b1c20"
                font.pixelSize: 11
                font.weight: Font.DemiBold
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 4
                color: restoreBtn.hovered ? "#7ce0d5" : "#5ad1c4"
            }
        }

        Button {
            id: dismissBtn
            objectName: "dismissAgentRecentBannerButton"
            visible: root.isRecentBanner
            implicitWidth: 24
            implicitHeight: 24
            padding: 0
            focusPolicy: Qt.NoFocus
            onClicked: if (root.agent) root.agent.dismissRecentBanner()

            contentItem: Text {
                text: "×"
                color: "#c8cbd4"
                font.pixelSize: 14
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 4
                color: dismissBtn.hovered ? "#3a454a" : "transparent"
            }
        }
    }
}
