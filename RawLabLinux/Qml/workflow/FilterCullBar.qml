import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "filterCullBar"

    required property var controller
    readonly property var wf: root.controller ? root.controller.workflow : null

    signal copyScopeRequested()
    signal syncScopeRequested()
    signal batchExportRequested()
    signal escapeFocusRequested()

    implicitHeight: 74
    color: Theme.dockSurface

    readonly property var colorPalette: [
        { id: "red", hex: "#e25555" },
        { id: "yellow", hex: "#e8c547" },
        { id: "green", hex: "#57b86a" },
        { id: "blue", hex: "#4e96eb" },
        { id: "purple", hex: "#a674e8" }
    ]

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        anchors.topMargin: 6
        anchors.bottomMargin: 6
        spacing: 6

        // Row 1: Library Filters
        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            TextField {
                id: searchField
                objectName: "librarySearchField"
                Layout.preferredWidth: 164
                Layout.preferredHeight: 26
                text: root.wf ? root.wf.filterSearchQuery : ""
                placeholderText: root.controller.trKey("搜索文件名…")
                placeholderTextColor: "#787882"
                color: "#eeeef2"
                font.pixelSize: 11
                onTextEdited: if (root.wf) root.wf.setFilterSearchQuery(text)
                onAccepted: root.escapeFocusRequested()
                Keys.onEscapePressed: function(event) {
                    focus = false
                    root.escapeFocusRequested()
                    event.accepted = true
                }
                background: Rectangle {
                    radius: 4
                    color: "#1c1d21"
                    border.width: 1
                    border.color: parent.activeFocus ? "#f2ce48" : "#3a3c44"
                }
            }

            // Star rating filter (>= N)
            Row {
                spacing: 2
                Repeater {
                    model: 5
                    delegate: Button {
                        required property int index
                        readonly property int stars: index + 1
                        readonly property bool active: root.wf && root.wf.filterMinRating >= stars
                        implicitWidth: 22; implicitHeight: 24; padding: 0; focusPolicy: Qt.NoFocus
                        onClicked: if (root.wf) root.wf.setFilterMinRating(root.wf.filterMinRating === stars ? 0 : stars)
                        contentItem: Text {
                            text: "★"
                            color: parent.active ? "#f2ce48" : "#6c6d78"
                            font.pixelSize: 13
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 3
                            color: parent.hovered ? "#34363e" : "transparent"
                        }
                    }
                }
            }

            // Flag filter pills: All / Picked / Rejected / Unrejected
            Repeater {
                model: [
                    { val: 1, label: "留用" },
                    { val: -1, label: "淘汰" },
                    { val: 2, label: "未淘汰" }
                ]
                delegate: FlatButton {
                    required property var modelData
                    readonly property bool active: root.wf && root.wf.filterFlag === modelData.val
                    compact: true
                    implicitHeight: 24
                    selected: active
                    text: root.controller.trKey(modelData.label)
                    onClicked: if (root.wf) root.wf.setFilterFlag(active ? 0 : modelData.val)
                }
            }

            // Color label filter dots
            Row {
                spacing: 4
                Repeater {
                    model: root.colorPalette
                    delegate: Rectangle {
                        required property var modelData
                        readonly property bool active: root.wf && root.wf.filterColor === modelData.id
                        width: 16; height: 16; radius: 8
                        anchors.verticalCenter: parent.verticalCenter
                        color: modelData.hex
                        opacity: active ? 1.0 : 0.45
                        border.width: active ? 2 : 1
                        border.color: active ? "#ffffff" : "#1c1d21"
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: if (root.wf) root.wf.setFilterColor(active ? "" : modelData.id)
                        }
                    }
                }
            }

            // Edited only pill
            FlatButton {
                objectName: "filterEditedOnlyButton"
                compact: true
                implicitHeight: 24
                selected: root.wf && root.wf.filterEditedOnly
                text: root.controller.trKey("仅已编辑")
                onClicked: if (root.wf) root.wf.setFilterEditedOnly(!root.wf.filterEditedOnly)
            }

            FlatButton {
                objectName: "clearFiltersButton"
                visible: root.wf && root.wf.hasActiveFilter
                compact: true
                destructive: true
                implicitHeight: 24
                text: root.controller.trKey("重置筛选")
                onClicked: if (root.wf) root.wf.clearFilters()
            }

            Item { Layout.fillWidth: true }

            Text {
                objectName: "filterCountLabel"
                text: (root.wf ? root.wf.filteredFolderPhotoCount : 0) + " / " + (root.wf ? root.wf.totalFolderPhotoCount : 0)
                color: "#b1b1bc"
                font.family: "monospace"
                font.pixelSize: 11
            }
        }

        // Row 2: Multi-Selection, Cull Shortcuts & Sync / Batch Export Actions
        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            FlatButton {
                objectName: "selectAllVisibleButton"
                compact: true; implicitHeight: 24
                enabled: root.wf && root.wf.filteredFolderPhotoCount > 0
                text: root.controller.trKey("全选")
                onClicked: if (root.wf) root.wf.selectAllVisible()
            }

            FlatButton {
                compact: true; implicitHeight: 24
                enabled: root.wf && root.wf.selectedPhotoCount > 0
                text: root.controller.trKey("取消选择")
                onClicked: if (root.wf) root.wf.clearSelection()
            }

            Text {
                objectName: "selectedCountLabel"
                text: root.controller.trKey("已选") + " " + (root.wf ? root.wf.selectedPhotoCount : 0)
                color: (root.wf && root.wf.selectedPhotoCount > 0) ? "#f2ce48" : "#848490"
                font.family: "monospace"
                font.pixelSize: 11
                font.weight: Font.DemiBold
            }

            Rectangle { Layout.preferredWidth: 1; Layout.preferredHeight: 16; color: "#3a3c44" }

            // Quick Pick / Reject buttons for selection
            Button {
                implicitHeight: 24; leftPadding: 8; rightPadding: 8; focusPolicy: Qt.NoFocus
                enabled: !(root.controller.agent && root.controller.agent.takeoverLocked) && (root.controller.hasPhoto || (root.wf && root.wf.selectedPhotoCount > 0))
                onClicked: if (root.wf) root.wf.togglePickFlag(true)
                contentItem: Text { text: root.controller.trKey("留用") + " (P)"; color: parent.enabled ? "#7ee08f" : "#6c6d78"; font.pixelSize: 10; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 4; color: parent.hovered ? "#2a382d" : "#1c1d21"; border.width: 1; border.color: "#3a3c44" }
            }

            Button {
                implicitHeight: 24; leftPadding: 8; rightPadding: 8; focusPolicy: Qt.NoFocus
                enabled: !(root.controller.agent && root.controller.agent.takeoverLocked) && (root.controller.hasPhoto || (root.wf && root.wf.selectedPhotoCount > 0))
                onClicked: if (root.wf) root.wf.toggleRejectFlag(true)
                contentItem: Text { text: root.controller.trKey("淘汰") + " (X)"; color: parent.enabled ? "#ff8c8c" : "#6c6d78"; font.pixelSize: 10; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 4; color: parent.hovered ? "#3b2626" : "#1c1d21"; border.width: 1; border.color: "#3a3c44" }
            }

            Text {
                visible: root.wf && root.wf.transferStatusMessage.length > 0
                Layout.fillWidth: true
                text: root.wf ? root.wf.transferStatusMessage : ""
                color: "#b1b1bc"
                font.pixelSize: 10
                elide: Text.ElideRight
            }

            Item { Layout.fillWidth: true; visible: !root.wf || root.wf.transferStatusMessage.length === 0 }

            FlatButton {
                objectName: "copyAdjustmentsBarButton"
                compact: true; implicitHeight: 24
                enabled: root.controller.hasPhoto && !(root.controller.agent && root.controller.agent.takeoverLocked)
                text: root.controller.trKey("复制调整")
                onClicked: root.copyScopeRequested()
            }

            FlatButton {
                objectName: "pasteAdjustmentsBarButton"
                compact: true; implicitHeight: 24
                enabled: !(root.controller.agent && root.controller.agent.takeoverLocked) && root.wf && root.wf.hasClipboard && (root.wf.selectedPhotoCount > 0 || root.controller.hasPhoto)
                text: root.controller.trKey("粘贴调整")
                onClicked: if (root.wf) root.wf.pasteToSelectedPhotos()
            }

            FlatButton {
                objectName: "syncAdjustmentsBarButton"
                compact: true; implicitHeight: 24
                enabled: !(root.controller.agent && root.controller.agent.takeoverLocked) && root.controller.hasPhoto && root.wf && root.wf.selectedPhotoCount >= 2
                text: root.controller.trKey("同步至所选")
                onClicked: root.syncScopeRequested()
            }

            FlatButton {
                objectName: "batchExportBarButton"
                compact: true; implicitHeight: 24
                selected: enabled
                enabled: !(root.controller.agent && root.controller.agent.takeoverLocked) && root.wf && root.wf.batchTargetCount > 0
                text: root.controller.trKey("批量导出") + " (" + (root.wf ? root.wf.batchTargetCount : 0) + ")"
                onClicked: root.batchExportRequested()
            }
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: "#3b3d45"
    }
}
