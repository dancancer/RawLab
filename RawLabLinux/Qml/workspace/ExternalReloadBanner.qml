import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "externalReloadBanner"

    required property var controller

    visible: root.controller.externalReloadBannerVisible
    implicitWidth: Math.min(parent ? parent.width - 32 : 540, bannerRow.implicitWidth + 28)
    implicitHeight: Math.max(40, bannerRow.implicitHeight + 16)
    radius: 8
    color: "#eb24262b"
    border.width: 1
    border.color: "#f2ce48"

    MouseArea {
        anchors.fill: parent
        z: -1
        acceptedButtons: Qt.AllButtons
    }

    RowLayout {
        id: bannerRow
        anchors.fill: parent
        anchors.leftMargin: 14
        anchors.rightMargin: 12
        spacing: 10

        EditorIcon {
            Layout.preferredWidth: 16
            Layout.preferredHeight: 16
            kind: "Info"
            color: "#f2ce48"
        }

        Text {
            Layout.fillWidth: true
            text: root.controller.externalReloadMessage.length > 0
                  ? root.controller.externalReloadMessage
                  : root.controller.trKey("检测到外部编辑更新")
            color: "#eeeef2"
            font.pixelSize: 12
            font.weight: Font.Medium
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
        }

        Button {
            objectName: "acceptExternalReloadButton"
            enabled: !(root.controller.agent && root.controller.agent.takeoverLocked)
            implicitHeight: 26
            leftPadding: 10
            rightPadding: 10
            focusPolicy: Qt.NoFocus
            text: root.controller.trKey("加载外部修改")
            onClicked: root.controller.acceptExternalReload()

            contentItem: Text {
                text: parent.text
                color: "#252110"
                font.pixelSize: 11
                font.weight: Font.DemiBold
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 4
                color: parent.hovered ? "#f7da6b" : "#f2ce48"
            }
        }

        Button {
            objectName: "keepLocalDraftButton"
            enabled: !(root.controller.agent && root.controller.agent.takeoverLocked)
            implicitHeight: 26
            leftPadding: 10
            rightPadding: 10
            focusPolicy: Qt.NoFocus
            text: root.controller.trKey("保留当前草稿")
            onClicked: root.controller.keepLocalDraftOverExternal()

            contentItem: Text {
                text: parent.text
                color: "#eeeef2"
                font.pixelSize: 11
                font.weight: Font.Medium
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 4
                color: parent.hovered ? "#41454d" : "#313339"
                border.width: 1
                border.color: "#444449"
            }
        }
    }
}
