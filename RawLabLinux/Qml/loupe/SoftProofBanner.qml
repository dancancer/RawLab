import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "softProofBanner"

    required property var controller
    readonly property var loupe: controller ? controller.loupe : null

    visible: controller !== null && controller.hasPhoto && loupe !== null && loupe.softProofEnabled
    width: Math.min(parent ? parent.width - 32 : 420, bannerRow.implicitWidth + 20)
    height: 30
    radius: 6
    color: "#e623252a"
    border.width: 1
    border.color: "#f2ce48"

    RowLayout {
        id: bannerRow
        anchors.fill: parent
        anchors.leftMargin: 10
        anchors.rightMargin: 8
        spacing: 8

        EditorIcon {
            Layout.preferredWidth: 14
            Layout.preferredHeight: 14
            kind: "SoftProof"
            color: "#f2ce48"
        }

        Text {
            objectName: "softProofBannerLabel"
            Layout.fillWidth: true
            text: root.loupe ? root.loupe.softProofBannerText : ""
            color: "#f2ce48"
            font.pixelSize: 11
            font.weight: Font.DemiBold
            elide: Text.ElideMiddle
            verticalAlignment: Text.AlignVCenter
        }

        Button {
            objectName: "exitSoftProofButton"
            implicitHeight: 20
            leftPadding: 7
            rightPadding: 7
            focusPolicy: Qt.NoFocus
            onClicked: if (root.loupe) root.loupe.setSoftProofEnabled(false)
            contentItem: Text {
                text: root.controller.trKey("退出软打样")
                color: "#eeeef2"
                font.pixelSize: 10
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 3
                color: parent.hovered ? "#41454d" : "#2f3138"
                border.width: 1
                border.color: "#444449"
            }
        }
    }
}
