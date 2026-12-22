import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "libraryDock"

    required property var controller
    property bool selectionMode: false

    signal openFolderRequested()

    color: "#232326"
    clip: true

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Folder header
        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 34
            Layout.leftMargin: 10
            Layout.rightMargin: 6
            spacing: 4

            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("文件夹")
                color: "#eeeef2"
                font.pixelSize: 12
                font.weight: Font.DemiBold
                verticalAlignment: Text.AlignVCenter
            }

            ToolbarIconButton {
                implicitWidth: 26
                implicitHeight: 26
                iconKind: "Add"
                iconSize: 15
                tooltipText: root.controller.trKey("添加目录") + " (Ctrl+O)"
                onClicked: root.openFolderRequested()
            }
        }

        // Folder tree area
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: root.selectionMode ? 0 : Math.min(180, Math.max(44, root.height * 0.24))
            Layout.fillHeight: root.selectionMode

            Rectangle {
                visible: root.controller.currentFolderPath.length > 0
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 6
                anchors.rightMargin: 6
                anchors.top: parent.top
                height: 28
                radius: 4
                color: "#34332d"

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    spacing: 6

                    EditorIcon {
                        Layout.preferredWidth: 15
                        Layout.preferredHeight: 15
                        kind: "Folder"
                        color: "#f2ce48"
                    }

                    Text {
                        Layout.fillWidth: true
                        text: root.controller.currentFolderName
                        color: "#f2ce48"
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                        verticalAlignment: Text.AlignVCenter
                    }

                    Text {
                        text: root.controller.folderPhotoNames.length
                        color: "#f2ce48"
                        font.family: "monospace"
                        font.pixelSize: 11
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }

            Text {
                visible: root.controller.currentFolderPath.length === 0
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                anchors.top: parent.top
                anchors.topMargin: 4
                text: root.controller.trKey("添加目录") + " (Ctrl+O)"
                color: "#848490"
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }
        }

        // Sidebar photos section (hidden in Select mode where center contact sheet owns thumbnails)
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: !root.selectionMode
            spacing: 0

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: "#444449"
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.margins: 8
                spacing: 3

                RowLayout {
                    Layout.fillWidth: true

                    Text {
                        Layout.fillWidth: true
                        text: root.controller.trKey("照片")
                        color: "#eeeef2"
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                    }

                    Text {
                        text: root.controller.folderPhotoNames.length
                        color: "#b1b1bc"
                        font.family: "monospace"
                        font.pixelSize: 11
                    }
                }

                Text {
                    Layout.fillWidth: true
                    visible: root.controller.currentFolderPath.length > 0
                    text: root.controller.currentFolderPath
                    color: "#b1b1bc"
                    font.family: "monospace"
                    font.pixelSize: 10
                    elide: Text.ElideMiddle
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: "#444449"
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                GridView {
                    id: photoGrid
                    anchors.fill: parent
                    anchors.margins: 6
                    clip: true
                    model: root.controller.folderPhotoNames
                    cellWidth: Math.max(96, Math.floor(width / 2))
                    cellHeight: 88

                    delegate: Item {
                        required property int index
                        required property string modelData
                        width: photoGrid.cellWidth
                        height: photoGrid.cellHeight

                        readonly property bool isCurrent: index === root.controller.currentFolderIndex

                        Rectangle {
                            anchors.fill: parent
                            anchors.margins: 3
                            radius: 4
                            color: isCurrent ? "#34332d" : (tileArea.containsMouse ? "#41454d" : "transparent")
                            border.width: isCurrent ? 1 : 0
                            border.color: isCurrent ? "#f2ce48" : "transparent"

                            ColumnLayout {
                                anchors.fill: parent
                                anchors.margins: 4
                                spacing: 4

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    radius: 3
                                    color: "#212124"

                                    EditorIcon {
                                        anchors.centerIn: parent
                                        width: 22
                                        height: 22
                                        kind: "Photo"
                                        color: isCurrent ? "#f2ce48" : "#848490"
                                    }
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: modelData
                                    color: isCurrent ? "#f2ce48" : "#eeeef2"
                                    font.pixelSize: 10
                                    font.family: "monospace"
                                    elide: Text.ElideMiddle
                                    horizontalAlignment: Text.AlignHCenter
                                }
                            }

                            MouseArea {
                                id: tileArea
                                anchors.fill: parent
                                hoverEnabled: true
                                onClicked: root.controller.openFolderPhoto(index)
                            }
                        }
                    }
                }

                Text {
                    visible: root.controller.folderPhotoNames.length === 0
                    anchors.centerIn: parent
                    width: parent.width - 24
                    text: root.controller.trKey("无照片")
                    color: "#848490"
                    font.pixelSize: 11
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                }
            }
        }
    }
}
