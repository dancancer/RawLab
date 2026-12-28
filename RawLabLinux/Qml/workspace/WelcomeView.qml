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
            color: "#eeeef2"
            font.pixelSize: 22
            font.weight: Font.DemiBold
        }

        Text {
            width: parent.width
            text: root.controller.trKey("打开文件夹") + " (Ctrl+Shift+O)"
            color: "#b1b1bc"
            font.pixelSize: 13
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
        }

        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 10
            topPadding: 4

            Button {
                id: primaryBtn
                objectName: "welcomeOpenFolderButton"
                implicitHeight: 34
                leftPadding: 16
                rightPadding: 16
                hoverEnabled: true
                focusPolicy: Qt.NoFocus
                text: root.controller.trKey("打开文件夹")
                onClicked: root.openFolderRequested()

                contentItem: Text {
                    text: primaryBtn.text
                    color: "#252110"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }

                background: Rectangle {
                    radius: 5
                    color: primaryBtn.down ? "#d9b73c" : (primaryBtn.hovered ? "#f7da6b" : "#f2ce48")
                }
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

            Button {
                id: secondaryBtn
                objectName: "welcomeOpenPhotoButton"
                implicitHeight: 34
                leftPadding: 16
                rightPadding: 16
                hoverEnabled: true
                focusPolicy: Qt.NoFocus
                text: root.controller.trKey("打开 RAW")
                onClicked: root.openFileRequested()

                contentItem: Text {
                    text: secondaryBtn.text
                    color: "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.Medium
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }

                background: Rectangle {
                    radius: 5
                    color: secondaryBtn.down ? "#515662" : (secondaryBtn.hovered ? "#41454d" : "#212124")
                    border.width: 1
                    border.color: "#444449"
                }
            }
        }
    }
}
