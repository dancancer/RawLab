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
        objectName: "selectionPhotoGrid"
        anchors.fill: parent
        anchors.margins: 14
        visible: root.controller.folderPhotos.length > 0
        clip: true
        model: root.visible ? root.controller.folderPhotos : []
        cellWidth: 184
        cellHeight: 162

        delegate: Item {
            required property int index
            required property var modelData
            width: contactSheet.cellWidth
            height: contactSheet.cellHeight
            readonly property bool isCurrent: index === root.controller.currentFolderIndex
            readonly property bool isEdited: Boolean(modelData.isEdited)
            readonly property bool hasSidecar: Boolean(modelData.hasSidecar)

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
                        clip: true

                        ThumbnailItem {
                            id: sheetThumb
                            anchors.fill: parent
                            anchors.margins: 2
                            sourcePath: modelData.path || ""
                            editRevision: modelData.editRevision !== undefined ? modelData.editRevision : 0
                            dataDir: root.controller.dataDir
                        }

                        EditorIcon {
                            visible: !sheetThumb.hasThumbnail
                            anchors.centerIn: parent
                            width: 28
                            height: 28
                            kind: "Photo"
                            color: isCurrent ? "#f2ce48" : "#848490"
                        }

                        Rectangle {
                            objectName: "sheetEditedBadge"
                            visible: isEdited
                            anchors.top: parent.top
                            anchors.right: parent.right
                            anchors.margins: 4
                            width: 20
                            height: 20
                            radius: 4
                            color: "#cc23252a"
                            border.width: 1
                            border.color: "#f2ce48"

                            EditorIcon {
                                anchors.centerIn: parent
                                width: 12
                                height: 12
                                kind: "Pencil"
                                color: "#f2ce48"
                            }
                        }

                        Rectangle {
                            visible: hasSidecar
                            anchors.left: parent.left
                            anchors.bottom: parent.bottom
                            anchors.margins: 4
                            width: sheetXmpText.implicitWidth + 8
                            height: 16
                            radius: 3
                            color: "#cc23252a"

                            Text {
                                id: sheetXmpText
                                anchors.centerIn: parent
                                text: "XMP"
                                color: "#b1b1bc"
                                font.family: "monospace"
                                font.pixelSize: 9
                            }
                        }
                    }

                    Text {
                        Layout.fillWidth: true
                        text: modelData.name || ""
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
        visible: root.controller.folderPhotos.length === 0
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
