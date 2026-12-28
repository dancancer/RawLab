import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Item {
    id: root
    objectName: "selectionContactSheet"

    required property var controller
    readonly property var wf: root.controller ? root.controller.workflow : null
    signal openFolderRequested()
    signal photoDoubleClicked(int index)
    signal copyScopeRequested()
    signal syncScopeRequested()
    signal batchExportRequested()
    signal focusCanvasRequested()

    function colorLabelHex(c) {
        if (c === "red") return "#e25555"
        if (c === "yellow") return "#e8c547"
        if (c === "green") return "#57b86a"
        if (c === "blue") return "#4e96eb"
        if (c === "purple") return "#a674e8"
        return "transparent"
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        FilterCullBar {
            Layout.fillWidth: true
            visible: root.wf && root.wf.totalFolderPhotoCount > 0
            controller: root.controller
            onCopyScopeRequested: root.copyScopeRequested()
            onSyncScopeRequested: root.syncScopeRequested()
            onBatchExportRequested: root.batchExportRequested()
            onEscapeFocusRequested: root.focusCanvasRequested()
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            GridView {
                id: contactSheet
                objectName: "selectionPhotoGrid"
                anchors.fill: parent
                anchors.margins: 14
                visible: root.controller.folderPhotos.length > 0
                clip: true
                model: root.visible ? root.controller.folderPhotos : []
                cellWidth: 184
                cellHeight: 168

                delegate: Item {
                    required property int index
                    required property var modelData
                    width: contactSheet.cellWidth
                    height: contactSheet.cellHeight
                    readonly property int folderIndex: modelData.index !== undefined ? modelData.index : index
                    readonly property bool isCurrent: folderIndex === root.controller.currentFolderIndex
                    readonly property bool isSelected: (root.wf && root.wf.selectedPhotoCount >= 0)
                        ? root.wf.isCanonicalPathSelected(modelData.canonicalPath || "")
                        : false
                    readonly property bool isEdited: Boolean(modelData.isEdited)
                    readonly property bool hasSidecar: Boolean(modelData.hasSidecar)
                    readonly property int rating: modelData.rating !== undefined ? modelData.rating : 0
                    readonly property int pickFlag: modelData.pickFlag !== undefined ? modelData.pickFlag : 0
                    readonly property string colorLabel: modelData.colorLabel || ""

                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: 6
                        radius: 5
                        color: isCurrent ? "#34332d" : (isSelected ? "#26303d" : (sheetArea.containsMouse ? "#2b2d33" : "#232326"))
                        border.width: (isCurrent || isSelected) ? 2 : 1
                        border.color: isCurrent ? "#f2ce48" : (isSelected ? "#7cb4f8" : "#36363b")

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
                                    opacity: pickFlag < 0 ? 0.48 : 1.0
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

                                // Top-left badges: multi-select check + Pick/Reject pill
                                Row {
                                    anchors.top: parent.top
                                    anchors.left: parent.left
                                    anchors.margins: 4
                                    spacing: 4

                                    Rectangle {
                                        visible: isSelected
                                        width: 18
                                        height: 18
                                        radius: 4
                                        color: "#f2ce48"
                                        EditorIcon {
                                            anchors.centerIn: parent
                                            width: 11
                                            height: 11
                                            kind: "Check"
                                            color: "#252110"
                                        }
                                    }

                                    Rectangle {
                                        objectName: "sheetPickFlagBadge"
                                        visible: pickFlag !== 0
                                        width: 18
                                        height: 18
                                        radius: 4
                                        color: pickFlag > 0 ? "#d91f3825" : "#d9452020"
                                        border.width: 1
                                        border.color: pickFlag > 0 ? "#7ee08f" : "#ff8c8c"
                                        Text {
                                            anchors.centerIn: parent
                                            text: pickFlag > 0 ? "P" : "X"
                                            color: pickFlag > 0 ? "#7ee08f" : "#ff8c8c"
                                            font.family: "monospace"
                                            font.pixelSize: 10
                                            font.bold: true
                                        }
                                    }
                                }

                                // Top-right badges: color label dot + edited pencil
                                Row {
                                    anchors.top: parent.top
                                    anchors.right: parent.right
                                    anchors.margins: 4
                                    spacing: 4

                                    Rectangle {
                                        objectName: "sheetColorLabelBadge"
                                        visible: colorLabel.length > 0
                                        width: 12
                                        height: 12
                                        radius: 6
                                        anchors.verticalCenter: parent.verticalCenter
                                        color: root.colorLabelHex(colorLabel)
                                        border.width: 1
                                        border.color: "#212124"
                                    }

                                    Rectangle {
                                        objectName: "sheetEditedBadge"
                                        visible: isEdited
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
                                }

                                // Bottom-left: XMP badge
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

                                // Bottom-right: Star rating badge
                                Rectangle {
                                    objectName: "sheetRatingBadge"
                                    visible: rating > 0
                                    anchors.right: parent.right
                                    anchors.bottom: parent.bottom
                                    anchors.margins: 4
                                    width: starsText.implicitWidth + 8
                                    height: 16
                                    radius: 3
                                    color: "#cc23252a"

                                    Text {
                                        id: starsText
                                        anchors.centerIn: parent
                                        text: "★".repeat(Math.min(5, Math.max(0, rating)))
                                        color: "#f2ce48"
                                        font.pixelSize: 10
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
                            onClicked: function(mouse) {
                                root.focusCanvasRequested()
                                const path = modelData.path || ""
                                if (root.wf && (mouse.modifiers & Qt.ControlModifier)) {
                                    root.wf.togglePhotoSelected(path)
                                } else if (root.wf && (mouse.modifiers & Qt.ShiftModifier)) {
                                    root.wf.selectPhotoRangeTo(path)
                                } else {
                                    if (root.wf) root.wf.selectPhotoSingle(path)
                                    root.controller.openFolderPhoto(folderIndex)
                                }
                            }
                            onDoubleClicked: {
                                root.controller.openFolderPhoto(folderIndex)
                                root.photoDoubleClicked(folderIndex)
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
                readonly property bool filteredEmpty: root.wf && root.wf.totalFolderPhotoCount > 0 && root.wf.hasActiveFilter

                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: parent.filteredEmpty
                        ? root.controller.trKey("无匹配照片")
                        : root.controller.trKey("无照片")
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
                    text: parent.filteredEmpty
                        ? root.controller.trKey("重置筛选")
                        : root.controller.trKey("打开文件夹")
                    onClicked: {
                        if (parent.filteredEmpty && root.wf) {
                            root.wf.clearFilters()
                        } else {
                            root.openFolderRequested()
                        }
                    }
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
    }
}
