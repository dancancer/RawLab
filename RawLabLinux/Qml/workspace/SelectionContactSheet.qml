import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Item {
    id: root
    objectName: "selectionContactSheet"

    required property var controller
    signal openFolderRequested()
    signal photoDoubleClicked(int index)

    GridView {
        id: contactSheet
        anchors.fill: parent
        anchors.margins: 14
        visible: root.controller.folderPhotoNames.length > 0
        clip: true
        model: root.controller.folderPhotoNames
        cellWidth: 176
        cellHeight: 152

        delegate: Item {
            required property int index
            required property string modelData
            width: contactSheet.cellWidth
            height: contactSheet.cellHeight
            readonly property bool isCurrent: index === root.controller.currentFolderIndex

            Rectangle {
                anchors.fill: parent
                anchors.margins: 6
                radius: 5
                color: isCurrent ? "#34332d" : (sheetArea.containsMouse ? "#2b2d33" : "#232326")
                border.width: 1
                border.color: isCurrent ? "#f2ce48" : "#36363b"

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 8
                    spacing: 6

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        radius: 3
                        color: "#212124"

                        EditorIcon {
                            anchors.centerIn: parent
                            width: 28
                            height: 28
                            kind: "Photo"
                            color: isCurrent ? "#f2ce48" : "#848490"
                        }
                    }

                    Text {
                        Layout.fillWidth: true
                        text: modelData
                        color: isCurrent ? "#f2ce48" : "#eeeef2"
                        font.pixelSize: 11
                        font.family: "monospace"
                        elide: Text.ElideMiddle
                        horizontalAlignment: Text.AlignHCenter
                    }
                }

                MouseArea {
                    id: sheetArea
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: root.controller.openFolderPhoto(index)
                    onDoubleClicked: {
                        root.controller.openFolderPhoto(index)
                        root.photoDoubleClicked(index)
                    }
                }
            }
        }
    }

    Column {
        objectName: "selectionEmptyNotice"
        anchors.centerIn: parent
        visible: root.controller.folderPhotoNames.length === 0
        spacing: 10

        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: root.controller.trKey("无照片")
            color: "#b1b1bc"
            font.pixelSize: 14
            font.weight: Font.Medium
        }

        Button {
            anchors.horizontalCenter: parent.horizontalCenter
            implicitHeight: 32
            leftPadding: 14
            rightPadding: 14
            focusPolicy: Qt.NoFocus
            text: root.controller.trKey("打开文件夹")
            onClicked: root.openFolderRequested()
            contentItem: Text {
                text: parent.text
                color: "#252110"
                font.pixelSize: 12
                font.weight: Font.DemiBold
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 5
                color: parent.hovered ? "#f7da6b" : "#f2ce48"
            }
        }
    }
}
