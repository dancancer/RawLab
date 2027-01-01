import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "storeRecoveryBanner"

    required property var controller
    readonly property var photoId: controller ? controller.photoIdentity : null

    visible: Boolean(root.photoId && root.photoId.recoveryBannerVisible)
    implicitWidth: Math.min(parent ? parent.width - 32 : 620, bannerRow.implicitWidth + 28)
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
            objectName: "storeRecoveryBannerText"
            Layout.fillWidth: true
            text: root.photoId ? root.photoId.recoveryNoticeMessage : ""
            color: "#eeeef2"
            font.pixelSize: 12
            font.weight: Font.Medium
            wrapMode: Text.WordWrap
            verticalAlignment: Text.AlignVCenter
        }

        Button {
            objectName: "dismissStoreRecoveryBannerButton"
            implicitHeight: 26
            leftPadding: 10
            rightPadding: 10
            focusPolicy: Qt.NoFocus
            text: root.controller.trKey("关闭")
            onClicked: if (root.photoId) root.photoId.dismissRecoveryNotice()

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
