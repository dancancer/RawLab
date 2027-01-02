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
    radius: Theme.radiusPopup
    color: Theme.overlaySurface
    border.width: 1
    border.color: Theme.accentBorder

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
            color: Theme.accent
        }

        Text {
            objectName: "storeRecoveryBannerText"
            Layout.fillWidth: true
            text: root.photoId ? root.photoId.recoveryNoticeMessage : ""
            color: Theme.foreground
            font.pixelSize: Theme.bodySize
            font.weight: Font.Medium
            wrapMode: Text.WordWrap
            verticalAlignment: Text.AlignVCenter
        }

        FlatButton {
            objectName: "dismissStoreRecoveryBannerButton"
            compact: true
            focusPolicy: Qt.NoFocus
            text: root.controller.trKey("关闭")
            onClicked: if (root.photoId) root.photoId.dismissRecoveryNotice()
        }
    }
}
