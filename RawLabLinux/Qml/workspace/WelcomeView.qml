import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Item {
    id: root
    objectName: "welcomeView"

    required property var controller
    signal openFolderRequested()
    signal openFileRequested()
    signal openCameraRequested()

    Column {
        anchors.centerIn: parent
        spacing: 14
        width: Math.min(parent.width - 48, 440)

        EditorIcon {
            anchors.horizontalCenter: parent.horizontalCenter
            width: 40
            height: 40
            kind: "Folder"
            color: "#b1b1bc"
        }

        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: root.controller.trKey("打开照片")
            color: Theme.foreground
            font.pixelSize: Theme.emptyTitleSize
            font.weight: Font.DemiBold
        }

        Text {
            width: parent.width
            text: root.controller.trKey("打开文件夹") + " (Ctrl+Shift+O)"
            color: Theme.muted
            font.pixelSize: Theme.bodySize
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
        }

        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 10
            topPadding: 4

            FlatButton {
                objectName: "welcomeOpenFolderButton"
                primary: true
                implicitHeight: 34
                leftPadding: 16
                rightPadding: 16
                text: root.controller.trKey("打开文件夹")
                onClicked: root.openFolderRequested()
            }

            CameraButton {
                objectName: "welcomeCameraButton"
                implicitHeight: 34
                leftPadding: 16
                rightPadding: 16
                focusPolicy: Qt.NoFocus
                text: root.controller.trKey("从相机导入")
                onClicked: root.openCameraRequested()
            }

            FlatButton {
                objectName: "welcomeOpenPhotoButton"
                implicitHeight: 34
                leftPadding: 16
                rightPadding: 16
                text: root.controller.trKey("打开 RAW")
                onClicked: root.openFileRequested()
            }
        }
    }
}
