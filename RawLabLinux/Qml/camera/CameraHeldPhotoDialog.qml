import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 照片已经离开相机但还没写进磁盘，只在内存里。必须由用户决定怎么办，所以不能用 Esc 关掉。
Popup {
    id: root
    objectName: "cameraHeldPhotoDialog"

    required property var link
    required property var strings
    property string folderText: ""
    property bool quitting: false
    property bool confirmingDiscard: false
    signal chooseFolderRequested()

    width: 560
    modal: true
    focus: true
    padding: 18
    closePolicy: Popup.NoAutoClose
    visible: link && link.heldPhoto.length > 0
    onAboutToShow: confirmingDiscard = false
    onOpened: retryButton.forceActiveFocus()

    background: Rectangle { color: "#292c32"; border.width: 1; border.color: "#6b4a45"; radius: 6 }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            EditorIcon { Layout.preferredWidth: 20; Layout.preferredHeight: 20; kind: "Clipping"; color: "#ffb09b" }
            Text {
                Layout.fillWidth: true
                text: root.confirmingDiscard ? root.strings.trKey("放弃这张照片？") : root.strings.trKey("照片还没有保存")
                color: "#eeeef2"
                font.pixelSize: 15
                font.weight: Font.DemiBold
                wrapMode: Text.WordWrap
            }
        }
        Text {
            objectName: "cameraHeldPhotoName"
            Layout.fillWidth: true
            text: root.link ? root.link.heldPhoto : ""
            textFormat: Text.PlainText
            color: "#f2ce48"
            font.family: "monospace"
            font.pixelSize: 13
            elide: Text.ElideMiddle
        }
        Text {
            Layout.fillWidth: true
            text: root.confirmingDiscard
                ? root.strings.trKey("相机里已经没有它的备份，放弃后无法找回。")
                : root.quitting ? root.strings.trKey("这张照片已经离开相机，现在只在 RawLab 的内存里。保存或放弃之后，RawLab 就会退出。")
                : root.strings.trKey("这张照片已经离开相机，现在只在 RawLab 的内存里。处理好之前请不要退出，也不能继续拍摄。")
            color: "#d8d8e0"
            font.pixelSize: 13
            wrapMode: Text.WordWrap
        }
        Text {
            visible: !root.confirmingDiscard && text.length > 0
            Layout.fillWidth: true
            text: root.link ? root.link.heldReason : ""
            textFormat: Text.PlainText
            color: "#ffb09b"
            font.pixelSize: 12
            wrapMode: Text.WordWrap
        }
        RowLayout {
            visible: !root.confirmingDiscard
            Layout.fillWidth: true
            spacing: 8
            Text { text: root.strings.trKey("保存到"); color: "#b1b1bc"; font.pixelSize: 12 }
            Text { Layout.fillWidth: true; text: root.folderText; textFormat: Text.PlainText; color: "#eeeef2"; font.pixelSize: 12; font.family: "monospace"; elide: Text.ElideMiddle }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 4
            spacing: 8

            CameraButton {
                objectName: "cameraHeldDiscard"
                visible: !root.confirmingDiscard
                danger: true
                text: root.strings.trKey("放弃照片") + "…"
                onClicked: { root.confirmingDiscard = true; keepButton.forceActiveFocus() }
            }
            Item { Layout.fillWidth: true }
            CameraButton {
                objectName: "cameraHeldChooseFolder"
                visible: !root.confirmingDiscard
                text: root.strings.trKey("更换保存位置") + "…"
                onClicked: root.chooseFolderRequested()
            }
            CameraButton {
                id: retryButton
                objectName: "cameraHeldRetry"
                visible: !root.confirmingDiscard
                primary: true
                text: root.strings.trKey("重试保存")
                onClicked: root.link.retryHeldPhoto()
            }
            CameraButton {
                objectName: "cameraHeldDiscardConfirm"
                visible: root.confirmingDiscard
                danger: true
                text: root.strings.trKey("放弃照片")
                onClicked: root.link.discardHeldPhoto()
            }
            CameraButton {
                id: keepButton
                objectName: "cameraHeldKeep"
                visible: root.confirmingDiscard
                primary: true
                text: root.strings.trKey("保留照片")
                onClicked: { root.confirmingDiscard = false; retryButton.forceActiveFocus() }
            }
        }
    }
}
