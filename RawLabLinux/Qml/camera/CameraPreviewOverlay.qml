import QtQuick
import QtQuick.Controls
import RawLabLinux

// 卡内照片的大图。它是相机给的预览，不是原件。
Rectangle {
    id: root
    objectName: "cameraPreviewOverlay"

    required property var link
    required property var strings

    visible: link && link.previewName.length > 0
    color: "#f0141416"
    onVisibleChanged: if (visible) forceActiveFocus()
    Keys.onPressed: function(event) {
        if (event.key !== Qt.Key_Escape && event.key !== Qt.Key_Space && event.key !== Qt.Key_Return) return
        root.link.closePreview()
        event.accepted = true
    }

    MouseArea { anchors.fill: parent; hoverEnabled: true; onClicked: root.link.closePreview(); onWheel: function(wheel) { wheel.accepted = true } }

    CameraImageItem {
        anchors.fill: parent
        anchors.margins: 40
        anchors.bottomMargin: 56
        image: root.link ? root.link.previewImage : undefined
    }
    BusyIndicator {
        anchors.centerIn: parent
        visible: root.link && root.link.previewLoading
        running: visible
        palette.dark: "#f2ce48"
    }
    Column {
        anchors.bottom: parent.bottom
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottomMargin: 16
        width: parent.width - 80
        spacing: 4
        Text {
            width: parent.width
            text: root.link ? root.link.previewName : ""
            textFormat: Text.PlainText
            color: "#eeeef2"
            font.pixelSize: 13
            font.family: "monospace"
            elide: Text.ElideMiddle
            horizontalAlignment: Text.AlignHCenter
        }
        Text {
            objectName: "cameraPreviewFailed"
            visible: root.link && root.link.previewFailed
            width: parent.width
            text: root.strings.trKey("相机没有提供这张照片的大图，仍可导入原件。")
            color: "#b1b1bc"
            font.pixelSize: 12
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
        }
    }
    ToolbarIconButton {
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.margins: 10
        iconKind: "Dismiss"
        iconSize: 18
        tooltipText: root.strings.trKey("关闭")
        Accessible.name: tooltipText
        onClicked: root.link.closePreview()
    }
}
