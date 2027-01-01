import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "toolbarRow"

    required property var controller
    property string workspaceMode: "editing"
    property bool libraryVisible: true
    property bool inspectorVisible: true
    property bool infoVisible: false
    property bool compactLayout: false
    readonly property bool compactToolbar: compactLayout || width < 1360
    readonly property bool takeoverLocked: controller && controller.agent && controller.agent.takeoverLocked

    signal openFolderRequested()
    signal toggleLibraryRequested()
    signal modeSelected(string mode)
    signal toggleInspectorRequested()
    signal toggleInfoRequested()
    signal fitRequested()
    signal actualSizeRequested()
    signal zoomInRequested()
    signal zoomOutRequested()
    signal toggleMarginRequested()
    signal toggleCropRequested()
    signal toggleMasksRequested()
    signal toggleSpotHealRequested()
    signal exportRequested()

    implicitHeight: 48
    color: Theme.raisedSurface

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 8
        anchors.rightMargin: 8
        spacing: 0

        // Left zone (equal flex weight to keep center pills dead-center)
        Item {
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            Layout.fillHeight: true

            Row {
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                spacing: 4

                ToolbarIconButton {
                    objectName: "openFolderButton"
                    iconKind: "Folder"
                    iconSize: 21
                    enabled: !root.takeoverLocked
                    tooltipText: root.controller.trKey("打开文件夹") + " (Ctrl+Shift+O)"
                    onClicked: root.openFolderRequested()
                }

                ToolbarIconButton {
                    objectName: "libraryToggleButton"
                    iconKind: "Library"
                    iconSize: 21
                    enabled: root.workspaceMode !== "preview"
                    active: root.libraryVisible && root.workspaceMode !== "preview"
                    tooltipText: root.controller.trKey("显示或收起文件树") + " (Ctrl+Alt+L)"
                    onClicked: root.toggleLibraryRequested()
                }
            }
        }

        // Center zone: Edit / Select / Preview mode pills
        Row {
            Layout.alignment: Qt.AlignVCenter
            spacing: 4

            WorkspaceModeButton {
                objectName: "modeEditingButton"
                iconKind: "Adjust"
                text: root.controller.trKey("编辑")
                tooltipText: text + " (D)"
                active: root.workspaceMode === "editing"
                onClicked: root.modeSelected("editing")
            }

            WorkspaceModeButton {
                objectName: "modeSelectionButton"
                iconKind: "ContactSheet"
                text: root.controller.trKey("选片")
                tooltipText: text + " (G)"
                active: root.workspaceMode === "selection"
                onClicked: root.modeSelected("selection")
            }

            WorkspaceModeButton {
                objectName: "modePreviewButton"
                iconKind: "Preview"
                text: root.controller.trKey("纯预览")
                tooltipText: text + " (F)"
                active: root.workspaceMode === "preview"
                onClicked: root.modeSelected("preview")
            }
        }

        // Right zone (equal flex weight)
        Item {
            id: rightZone
            objectName: "toolbarRightZone"
            Layout.fillWidth: true
            Layout.preferredWidth: 1
            Layout.fillHeight: true

            Row {
                id: rightActionRow
                objectName: "toolbarRightRow"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: root.compactToolbar ? 2 : 4

                ToolbarIconButton {
                    objectName: "undoToolbarButton"
                    iconKind: "Undo"
                    iconSize: 20
                    enabled: root.controller.hasPhoto && root.controller.localTools.object.canUndoStep && !root.takeoverLocked
                    tooltipText: root.controller.localTools.object.undoStepText + " (Ctrl+Z)"
                    onClicked: root.controller.localTools.object.undoStep()
                }

                ToolbarIconButton {
                    objectName: "redoToolbarButton"
                    iconKind: "Redo"
                    iconSize: 20
                    enabled: root.controller.hasPhoto && root.controller.canRedo && !root.takeoverLocked
                    tooltipText: root.controller.redoActionText + " (Ctrl+Shift+Z)"
                    onClicked: root.controller.redo()
                }

                ToolbarIconButton {
                    objectName: "cropToolbarButton"
                    iconKind: "Geometry"
                    iconSize: 20
                    enabled: root.controller.hasPhoto && !root.takeoverLocked
                    active: root.controller.cropToolActive
                    tooltipText: root.controller.trKey("裁切与几何") + " (R)"
                    onClicked: root.toggleCropRequested()
                }

                ToolbarIconButton {
                    objectName: "masksToolbarButton"
                    iconKind: "LocalMask"
                    iconSize: 20
                    enabled: root.controller.hasPhoto && !root.takeoverLocked
                    active: root.controller.localTools && root.controller.localTools.localMasksToolActive
                    tooltipText: root.controller.trKey("局部蒙版")
                    onClicked: root.toggleMasksRequested()
                }

                ToolbarIconButton {
                    objectName: "spotHealToolbarButton"
                    iconKind: "SpotHeal"
                    iconSize: 20
                    enabled: root.controller.hasPhoto && !root.takeoverLocked
                    active: root.controller.localTools && root.controller.localTools.spotHealToolActive
                    tooltipText: root.controller.trKey("污点修复") + " (Q)"
                    onClicked: root.toggleSpotHealRequested()
                }

                ToolbarIconButton {
                    objectName: "splitCompareButton"
                    visible: !root.compactToolbar
                    iconKind: "SplitCompare"
                    iconSize: 20
                    enabled: root.controller.hasPhoto
                    active: root.controller.loupe && root.controller.loupe.splitCompareActive
                    tooltipText: root.controller.trKey("分屏对比") + " (Y)"
                    onClicked: if (root.controller.loupe) root.controller.loupe.toggleSplitCompare()
                }

                ToolbarIconButton {
                    objectName: "compareButton"
                    visible: !root.compactToolbar
                    iconKind: "Compare"
                    iconSize: 21
                    enabled: root.controller.hasPhoto
                    active: root.controller.comparingBefore
                    tooltipText: root.controller.trKey("查看调整前") + " (\\)"
                    onClicked: root.controller.setComparingBefore(!root.controller.comparingBefore)
                }

                ToolbarIconButton {
                    objectName: "clippingButton"
                    visible: !root.compactToolbar
                    iconKind: "Clipping"
                    iconSize: 19
                    enabled: root.controller.hasPhoto
                    active: root.controller.loupe && root.controller.loupe.clippingWarningsEnabled
                    tooltipText: root.controller.trKey("溢出警告") + " (J)"
                    onClicked: if (root.controller.loupe) root.controller.loupe.toggleClippingWarnings()
                }

                ToolbarIconButton {
                    objectName: "focusPointButton"
                    visible: !root.compactToolbar
                    iconKind: "FocusPoint"
                    iconSize: 19
                    enabled: root.controller.hasPhoto
                    active: root.controller.loupe && root.controller.loupe.focusOverlayEnabled
                    tooltipText: root.controller.trKey("显示对焦点") + " (Shift+F)"
                    onClicked: if (root.controller.loupe) root.controller.loupe.toggleFocusOverlay()
                }

                ToolbarIconButton {
                    id: zoomButton
                    objectName: "zoomButton"
                    iconKind: "Zoom"
                    iconSize: 20
                    enabled: root.controller.hasPhoto && !root.controller.cropToolActive
                    active: !root.controller.fitMode
                    tooltipText: root.controller.trKey("缩放与显示")
                    onClicked: zoomMenu.popup(zoomButton, zoomButton.width - zoomMenu.width, zoomButton.height + 4)
                }

                ToolbarIconButton {
                    objectName: "infoButton"
                    visible: !root.compactToolbar
                    iconKind: "Info"
                    iconSize: 20
                    enabled: root.controller.hasPhoto
                    active: root.infoVisible
                    tooltipText: root.controller.trKey("照片信息") + " (I)"
                    onClicked: root.toggleInfoRequested()
                }

                ToolbarIconButton {
                    objectName: "exportButton"
                    visible: !root.compactToolbar
                    iconKind: "Export"
                    iconSize: 20
                    enabled: root.controller.hasPhoto && !root.controller.exporting && !root.takeoverLocked
                    active: root.controller.exporting
                    tooltipText: root.controller.trKey("导出照片") + " (Ctrl+Shift+E)"
                    onClicked: root.exportRequested()
                }

                ToolbarIconButton {
                    id: overflowButton
                    objectName: "toolbarOverflowButton"
                    visible: root.compactToolbar
                    iconKind: "More"
                    iconSize: 20
                    active: root.infoVisible || root.controller.exporting || root.controller.comparingBefore ||
                            (root.controller.loupe && (root.controller.loupe.splitCompareActive ||
                             root.controller.loupe.clippingWarningsEnabled || root.controller.loupe.focusOverlayEnabled))
                    tooltipText: root.controller.trKey("更多")
                    onClicked: overflowMenu.popup(overflowButton, overflowButton.width - overflowMenu.width, overflowButton.height + 4)
                }

                ToolbarIconButton {
                    objectName: "inspectorToggleButton"
                    iconKind: "Inspector"
                    iconSize: 21
                    enabled: root.workspaceMode === "editing" && root.controller.hasPhoto
                    active: root.inspectorVisible && root.workspaceMode === "editing" && root.controller.hasPhoto
                    tooltipText: root.controller.trKey("展开调整栏") + " (Ctrl+Alt+A)"
                    onClicked: root.toggleInspectorRequested()
                }
            }
        }
    }

    Menu {
        id: zoomMenu
        width: 224
        padding: 4
        background: Rectangle {
            color: Theme.popupSurface
            border.width: 1
            border.color: Theme.outline
            radius: Theme.radiusControl
        }

        MenuItem {
            text: root.controller.trKey("适合窗口") + " (Ctrl+0)"
            onTriggered: root.fitRequested()
            contentItem: Text { text: parent.text; color: "#eeeef2"; font.pixelSize: 12; verticalAlignment: Text.AlignVCenter }
            background: Rectangle { radius: 3; color: parent.highlighted ? "#41454d" : "transparent" }
        }
        MenuItem {
            text: root.controller.trKey("实际像素 · 100%") + " (Ctrl+1)"
            onTriggered: root.actualSizeRequested()
            contentItem: Text { text: parent.text; color: "#eeeef2"; font.pixelSize: 12; verticalAlignment: Text.AlignVCenter }
            background: Rectangle { radius: 3; color: parent.highlighted ? "#41454d" : "transparent" }
        }
        MenuSeparator {
            padding: 4
            contentItem: Rectangle { implicitHeight: 1; color: "#444449" }
        }
        MenuItem {
            text: root.controller.trKey("放大") + " (Ctrl++)"
            onTriggered: root.zoomInRequested()
            contentItem: Text { text: parent.text; color: "#eeeef2"; font.pixelSize: 12; verticalAlignment: Text.AlignVCenter }
            background: Rectangle { radius: 3; color: parent.highlighted ? "#41454d" : "transparent" }
        }
        MenuItem {
            text: root.controller.trKey("缩小") + " (Ctrl+-)"
            onTriggered: root.zoomOutRequested()
            contentItem: Text { text: parent.text; color: "#eeeef2"; font.pixelSize: 12; verticalAlignment: Text.AlignVCenter }
            background: Rectangle { radius: 3; color: parent.highlighted ? "#41454d" : "transparent" }
        }
        MenuSeparator {
            padding: 4
            contentItem: Rectangle { implicitHeight: 1; color: "#444449" }
        }
        MenuItem {
            text: (root.controller.canvasMargin > 0 ? "✓ " : "") + root.controller.trKey("照片四周留白")
            onTriggered: root.toggleMarginRequested()
            contentItem: Text {
                text: parent.text
                color: root.controller.canvasMargin > 0 ? "#f2ce48" : "#eeeef2"
                font.pixelSize: 12
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle { radius: 3; color: parent.highlighted ? "#41454d" : "transparent" }
        }
    }

    Menu {
        id: overflowMenu
        width: 210
        padding: 4
        background: Rectangle {
            color: Theme.popupSurface
            border.width: 1
            border.color: Theme.outline
            radius: Theme.radiusControl
        }
        MenuItem {
            enabled: root.controller.hasPhoto && !root.controller.exporting && !root.takeoverLocked
            text: root.controller.trKey("导出照片") + "… (Ctrl+Shift+E)"
            onTriggered: root.exportRequested()
            contentItem: Text {
                text: parent.text
                color: parent.enabled ? "#eeeef2" : "#787882"
                font.pixelSize: 12
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle { radius: 3; color: parent.highlighted ? "#41454d" : "transparent" }
        }
        MenuItem {
            enabled: root.controller.hasPhoto
            text: (root.controller.loupe && root.controller.loupe.splitCompareActive ? "✓ " : "") + root.controller.trKey("分屏对比") + " (Y)"
            onTriggered: if (root.controller.loupe) root.controller.loupe.toggleSplitCompare()
            contentItem: Text {
                text: parent.text
                color: parent.enabled ? (root.controller.loupe && root.controller.loupe.splitCompareActive ? "#f2ce48" : "#eeeef2") : "#787882"
                font.pixelSize: 12
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle { radius: 3; color: parent.highlighted ? "#41454d" : "transparent" }
        }
        MenuItem {
            enabled: root.controller.hasPhoto
            text: (root.controller.comparingBefore ? "✓ " : "") + root.controller.trKey("查看调整前") + " (\\)"
            onTriggered: root.controller.setComparingBefore(!root.controller.comparingBefore)
            contentItem: Text {
                text: parent.text
                color: parent.enabled ? (root.controller.comparingBefore ? "#f2ce48" : "#eeeef2") : "#787882"
                font.pixelSize: 12
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle { radius: 3; color: parent.highlighted ? "#41454d" : "transparent" }
        }
        MenuItem {
            enabled: root.controller.hasPhoto
            text: (root.controller.loupe && root.controller.loupe.clippingWarningsEnabled ? "✓ " : "") + root.controller.trKey("溢出警告") + " (J)"
            onTriggered: if (root.controller.loupe) root.controller.loupe.toggleClippingWarnings()
            contentItem: Text {
                text: parent.text
                color: parent.enabled ? (root.controller.loupe && root.controller.loupe.clippingWarningsEnabled ? "#f2ce48" : "#eeeef2") : "#787882"
                font.pixelSize: 12
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle { radius: 3; color: parent.highlighted ? "#41454d" : "transparent" }
        }
        MenuItem {
            enabled: root.controller.hasPhoto
            text: (root.controller.loupe && root.controller.loupe.focusOverlayEnabled ? "✓ " : "") + root.controller.trKey("显示对焦点") + " (Shift+F)"
            onTriggered: if (root.controller.loupe) root.controller.loupe.toggleFocusOverlay()
            contentItem: Text {
                text: parent.text
                color: parent.enabled ? (root.controller.loupe && root.controller.loupe.focusOverlayEnabled ? "#f2ce48" : "#eeeef2") : "#787882"
                font.pixelSize: 12
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle { radius: 3; color: parent.highlighted ? "#41454d" : "transparent" }
        }
        MenuItem {
            enabled: root.controller.hasPhoto
            text: (root.infoVisible ? "✓ " : "") + root.controller.trKey("照片信息") + " (I)"
            onTriggered: root.toggleInfoRequested()
            contentItem: Text {
                text: parent.text
                color: parent.enabled ? (root.infoVisible ? "#f2ce48" : "#eeeef2") : "#787882"
                font.pixelSize: 12
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle { radius: 3; color: parent.highlighted ? "#41454d" : "transparent" }
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: Theme.divider
    }
}
