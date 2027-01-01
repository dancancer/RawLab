import QtQuick
import QtQuick.Layouts
import RawLabLinux

// “只看这一层”开启时显示在图层列表上方的提示条。
Rectangle {
    id: root
    objectName: "maskIsolationBanner"
    required property var controller
    readonly property var lt: controller ? controller.localTools : null

    implicitHeight: bannerRow.implicitHeight + 12
    radius: Theme.radiusControl
    color: "#2e2818"
    border.width: 1
    border.color: Theme.accentBorder

    RowLayout {
        id: bannerRow
        anchors.fill: parent
        anchors.leftMargin: 8
        anchors.rightMargin: 8
        anchors.topMargin: 6
        anchors.bottomMargin: 6
        spacing: 6

        EditorIcon {
            Layout.preferredWidth: 13
            Layout.preferredHeight: 13
            kind: "Eye"
            color: Theme.accent
        }

        Text {
            objectName: "maskIsolationBannerText"
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            text: root.lt ? root.lt.isolationBannerText : ""
            color: Theme.foreground
            font.pixelSize: Theme.captionSize
            wrapMode: Text.Wrap
            verticalAlignment: Text.AlignVCenter
        }

        FlatButton {
            objectName: "maskIsolationShowAllButton"
            compact: true
            focusPolicy: Qt.TabFocus
            implicitHeight: 24
            text: root.controller.trKey("显示全部")
            onClicked: if (root.lt) root.lt.exitMaskLayerIsolation()
        }
    }
}
