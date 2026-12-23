import QtQuick
import QtQuick.Layouts
import RawLabLinux

// 照片列表下方：选了什么、导入到哪一张，以及开始和停止。
Rectangle {
    id: root
    objectName: "cameraImportBar"

    required property var link
    required property var strings
    readonly property var photos: link ? link.photos : null
    readonly property bool importing: link && link.phase === "importing"

    implicitHeight: 56
    color: "#292c32"

    Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: "#444449" }

    RowLayout {
        visible: !root.importing
        anchors.fill: parent
        anchors.leftMargin: 16
        anchors.rightMargin: 16
        spacing: 10

        CameraButton {
            objectName: "cameraSelectNewButton"
            enabled: root.photos && root.photos.newCount > 0
            text: root.strings.trKey("选择未导入的 {0} 张").replace("{0}", root.photos ? root.photos.newCount : 0)
            onClicked: root.photos.selectAllNew()
        }
        CameraButton {
            visible: root.photos && root.photos.selectedCount > 0
            text: root.strings.trKey("取消选择")
            onClicked: root.photos.clearSelection()
        }
        Text {
            objectName: "cameraSelectionText"
            Layout.fillWidth: true
            text: root.photos && root.photos.selectedCount > 0
                ? root.strings.trKey("已选 {0} 张").replace("{0}", root.photos.selectedCount) + " · " + root.photos.selectedSize
                : root.strings.trKey("相机中的原照片会保留。")
            color: "#b1b1bc"
            font.pixelSize: 12
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignRight
        }
        CameraButton {
            objectName: "cameraImportButton"
            primary: true
            iconKind: "Export"
            enabled: root.link && root.link.phase === "ready" && root.photos.selectedCount > 0
            text: root.strings.trKey("导入 {0} 个文件").replace("{0}", root.photos ? root.photos.selectedCount : 0)
            onClicked: root.link.importSelected()
        }
    }

    RowLayout {
        visible: root.importing
        anchors.fill: parent
        anchors.leftMargin: 16
        anchors.rightMargin: 16
        spacing: 14

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 6
            RowLayout {
                Layout.fillWidth: true
                Text {
                    objectName: "cameraImportStatus"
                    text: root.strings.trKey("正在导入照片…") + " " + (root.link ? root.link.importDone + " / " + root.link.importTotal : "")
                    color: "#eeeef2"
                    font.pixelSize: 12
                }
                Text {
                    Layout.fillWidth: true
                    text: root.link ? root.link.importName : ""
                    textFormat: Text.PlainText
                    color: "#9a9ca8"
                    font.pixelSize: 11
                    font.family: "monospace"
                    elide: Text.ElideMiddle
                    horizontalAlignment: Text.AlignRight
                }
            }
            Rectangle {
                objectName: "cameraImportProgress"
                Layout.fillWidth: true
                Layout.preferredHeight: 5
                radius: 2.5
                color: "#212124"
                readonly property real value: root.link ? root.link.importProgress : 0
                Accessible.role: Accessible.ProgressBar
                Accessible.name: Math.round(value * 100) + "%"
                Rectangle { width: parent.width * parent.value; height: parent.height; radius: 2.5; color: "#f2ce48" }
            }
        }
        CameraButton {
            objectName: "cameraStopImportButton"
            text: root.strings.trKey("停止导入")
            onClicked: root.link.stopImport()
        }
    }
}
