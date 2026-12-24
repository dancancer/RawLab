import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "libraryDock"

    required property var controller
    readonly property var wf: root.controller ? root.controller.workflow : null
    property bool selectionMode: false

    signal openFolderRequested()
    signal addFolderRequested()

    function colorLabelHex(c) {
        if (c === "red") return "#e25555"
        if (c === "yellow") return "#e8c547"
        if (c === "green") return "#57b86a"
        if (c === "blue") return "#4e96eb"
        if (c === "purple") return "#a674e8"
        return "transparent"
    }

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
                objectName: "addWorkspaceFolderButton"
                implicitWidth: 26
                implicitHeight: 26
                iconKind: "Add"
                iconSize: 15
                enabled: !(root.controller.agent && root.controller.agent.takeoverLocked)
                tooltipText: root.controller.trKey("添加目录")
                onClicked: root.addFolderRequested()
            }
        }

        // Multi-root collapsible folder tree
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: root.selectionMode ? 0 : Math.min(220, Math.max(64, root.height * 0.28))
            Layout.fillHeight: root.selectionMode

            ListView {
                id: folderTreeView
                objectName: "folderTreeView"
                anchors.fill: parent
                anchors.leftMargin: 6
                anchors.rightMargin: 6
                anchors.bottomMargin: 4
                visible: root.controller.folderTreeNodes.length > 0
                clip: true
                spacing: 2
                model: root.controller.folderTreeNodes

                delegate: Rectangle {
                    required property var modelData
                    readonly property bool isSelected: Boolean(modelData.selected)
                    readonly property bool isRoot: Boolean(modelData.isRoot)
                    readonly property bool hasSubdirs: Boolean(modelData.hasSubdirs)
                    readonly property bool isExpanded: Boolean(modelData.expanded)

                    width: folderTreeView.width
                    height: 28
                    radius: 4
                    color: isSelected ? "#34332d" : (rowHover.hovered ? "#2f3137" : "transparent")

                    HoverHandler {
                        id: rowHover
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 4 + (modelData.depth !== undefined ? modelData.depth * 14 : 0)
                        anchors.rightMargin: 6
                        spacing: 4

                        Item {
                            Layout.preferredWidth: 16
                            Layout.preferredHeight: 16

                            EditorIcon {
                                anchors.centerIn: parent
                                width: 12
                                height: 12
                                visible: hasSubdirs
                                kind: "ChevronDown"
                                color: isSelected ? "#f2ce48" : "#848490"
                                rotation: isExpanded ? 0 : -90
                            }

                            MouseArea {
                                anchors.fill: parent
                                enabled: hasSubdirs
                                cursorShape: hasSubdirs ? Qt.PointingHandCursor : Qt.ArrowCursor
                                onClicked: function(mouse) {
                                    mouse.accepted = true
                                    root.controller.toggleWorkspaceFolderExpanded(modelData.path)
                                }
                            }
                        }

                        EditorIcon {
                            Layout.preferredWidth: 15
                            Layout.preferredHeight: 15
                            kind: "Folder"
                            color: isSelected ? "#f2ce48" : "#b1b1bc"
                        }

                        Text {
                            Layout.fillWidth: true
                            text: modelData.name || ""
                            color: isSelected ? "#f2ce48" : "#eeeef2"
                            font.pixelSize: 12
                            font.weight: isSelected ? Font.DemiBold : Font.Normal
                            elide: Text.ElideRight
                            verticalAlignment: Text.AlignVCenter
                        }

                        Text {
                            text: modelData.photoCount !== undefined ? modelData.photoCount : 0
                            color: isSelected ? "#f2ce48" : "#848490"
                            font.family: "monospace"
                            font.pixelSize: 11
                            verticalAlignment: Text.AlignVCenter
                        }

                        Item {
                            visible: isRoot && !(root.controller.agent && root.controller.agent.takeoverLocked) && (rowHover.hovered || isSelected)
                            Layout.preferredWidth: 18
                            Layout.preferredHeight: 18

                            EditorIcon {
                                anchors.centerIn: parent
                                width: 11
                                height: 11
                                kind: "Dismiss"
                                color: removeArea.containsMouse ? "#ffb09b" : "#848490"
                            }

                            MouseArea {
                                id: removeArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: function(mouse) {
                                    mouse.accepted = true
                                    root.controller.removeWorkspaceFolder(modelData.path)
                                }
                            }

                            ToolTip.visible: removeArea.containsMouse
                            ToolTip.delay: 450
                            ToolTip.text: root.controller.trKey("移除目录")
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        z: -1
                        onClicked: root.controller.selectWorkspaceFolder(modelData.path)
                    }
                }
            }

            Text {
                visible: root.controller.folderTreeNodes.length === 0
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                anchors.top: parent.top
                anchors.topMargin: 4
                text: root.controller.trKey("打开文件夹") + " (Ctrl+Shift+O)"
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
                    spacing: 4

                    Text {
                        Layout.fillWidth: true
                        text: root.controller.trKey("照片")
                        color: "#eeeef2"
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                    }

                    Button {
                        visible: root.wf && root.wf.hasActiveFilter
                        implicitHeight: 18
                        leftPadding: 6
                        rightPadding: 6
                        focusPolicy: Qt.NoFocus
                        onClicked: if (root.wf) root.wf.clearFilters()
                        contentItem: Text {
                            text: root.controller.trKey("重置筛选")
                            color: "#ffb09b"
                            font.pixelSize: 9
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 3
                            color: parent.hovered ? "#3b2a2b" : "#2b2122"
                            border.width: 1
                            border.color: "#7a4448"
                        }
                    }

                    Text {
                        text: (root.wf && root.wf.hasActiveFilter)
                            ? (root.controller.folderPhotos.length + "/" + root.wf.totalFolderPhotoCount)
                            : root.controller.folderPhotos.length
                        color: (root.wf && root.wf.hasActiveFilter) ? "#f2ce48" : "#b1b1bc"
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
                    objectName: "libraryPhotoGrid"
                    anchors.fill: parent
                    anchors.margins: 6
                    clip: true
                    model: (root.visible && !root.selectionMode) ? root.controller.folderPhotos : []
                    cellWidth: Math.max(96, Math.floor(width / 2))
                    cellHeight: 92

                    delegate: Item {
                        required property int index
                        required property var modelData
                        width: photoGrid.cellWidth
                        height: photoGrid.cellHeight

                        readonly property int folderIndex: modelData.index !== undefined ? modelData.index : index
                        readonly property bool isCurrent: folderIndex === root.controller.currentFolderIndex
                        readonly property bool isEdited: Boolean(modelData.isEdited)
                        readonly property bool hasSidecar: Boolean(modelData.hasSidecar)
                        readonly property int rating: modelData.rating !== undefined ? modelData.rating : 0
                        readonly property int pickFlag: modelData.pickFlag !== undefined ? modelData.pickFlag : 0
                        readonly property string colorLabel: modelData.colorLabel || ""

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
                                    clip: true

                                    ThumbnailItem {
                                        id: thumbItem
                                        anchors.fill: parent
                                        anchors.margins: 2
                                        opacity: pickFlag < 0 ? 0.48 : 1.0
                                        sourcePath: modelData.path || ""
                                        editRevision: modelData.editRevision !== undefined ? modelData.editRevision : 0
                                        dataDir: root.controller.dataDir
                                    }

                                    EditorIcon {
                                        visible: !thumbItem.hasThumbnail
                                        anchors.centerIn: parent
                                        width: 22
                                        height: 22
                                        kind: "Photo"
                                        color: isCurrent ? "#f2ce48" : "#848490"
                                    }

                                    Rectangle {
                                        objectName: "editedBadge"
                                        visible: isEdited
                                        anchors.top: parent.top
                                        anchors.right: parent.right
                                        anchors.margins: 3
                                        width: 16
                                        height: 16
                                        radius: 3
                                        color: "#cc23252a"
                                        border.width: 1
                                        border.color: "#f2ce48"

                                        EditorIcon {
                                            anchors.centerIn: parent
                                            width: 10
                                            height: 10
                                            kind: "Pencil"
                                            color: "#f2ce48"
                                        }
                                    }

                                    Rectangle {
                                        visible: colorLabel.length > 0
                                        anchors.top: parent.top
                                        anchors.left: parent.left
                                        anchors.margins: 3
                                        width: 9
                                        height: 9
                                        radius: 5
                                        color: root.colorLabelHex(colorLabel)
                                        border.width: 1
                                        border.color: "#212124"
                                    }

                                    Rectangle {
                                        visible: rating > 0
                                        anchors.right: parent.right
                                        anchors.bottom: parent.bottom
                                        anchors.margins: 3
                                        width: libStarTxt.implicitWidth + 5
                                        height: 13
                                        radius: 2
                                        color: "#cc23252a"
                                        Text {
                                            id: libStarTxt
                                            anchors.centerIn: parent
                                            text: "★" + rating
                                            color: "#f2ce48"
                                            font.family: "monospace"
                                            font.pixelSize: 8
                                        }
                                    }

                                    Rectangle {
                                        visible: hasSidecar
                                        anchors.left: parent.left
                                        anchors.bottom: parent.bottom
                                        anchors.margins: 3
                                        width: xmpLabel.implicitWidth + 6
                                        height: 13
                                        radius: 2
                                        color: "#cc23252a"

                                        Text {
                                            id: xmpLabel
                                            anchors.centerIn: parent
                                            text: "XMP"
                                            color: "#b1b1bc"
                                            font.family: "monospace"
                                            font.pixelSize: 8
                                        }
                                    }
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: modelData.name || ""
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
                                onClicked: {
                                    if (root.wf) root.wf.clearSelection()
                                    root.controller.openFolderPhoto(folderIndex)
                                }
                            }
                        }
                    }
                }

                Text {
                    visible: root.controller.folderPhotos.length === 0
                    anchors.centerIn: parent
                    width: parent.width - 24
                    text: (root.wf && root.wf.totalFolderPhotoCount > 0 && root.wf.hasActiveFilter)
                        ? root.controller.trKey("无匹配照片")
                        : root.controller.trKey("无照片")
                    color: "#848490"
                    font.pixelSize: 11
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                }
            }
        }
    }
}
