import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "menuBarRow"

    required property var controller
    required property UpdateController updates
    property bool selectionMode: false
    property bool libraryVisible: true
    property bool inspectorVisible: true
    property bool infoVisible: false

    signal openFolderRequested()
    signal openFileRequested()
    signal openCameraRequested()
    signal exportRequested()
    signal batchExportRequested()
    signal copyAdjustmentsRequested()
    signal importTransferJsonRequested()
    signal exportTransferJsonRequested()
    signal savePresetRequested()
    signal quitRequested()
    signal toggleLibraryRequested()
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
    signal openColorProfileRequested()
    signal openShortcutsRequested()
    signal openAgentSettingsRequested()
    signal openAiModelRequested()
    signal aboutRequested()
    signal releasePageRequested()
    readonly property bool takeoverLocked: controller && controller.agent && controller.agent.takeoverLocked

    implicitHeight: 28
    color: Theme.raisedSurface

    component DarkMenu: Menu {
        width: 248
        padding: 4
        background: Rectangle {
            color: Theme.popupSurface
            border.width: 1
            border.color: Theme.outline
            radius: Theme.radiusControl
        }
    }

    component DarkMenuItem: MenuItem {
        id: item
        property bool checkedState: false
        property string shortcutHint: ""
        implicitHeight: 28
        leftPadding: 10
        rightPadding: 10
        contentItem: RowLayout {
            spacing: 12
            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: (item.checkedState ? "✓ " : "") + item.text
                color: item.enabled ? (item.checkedState ? Theme.accent : Theme.foreground) : Theme.disabledText
                font.pixelSize: Theme.bodySize
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }
            Text {
                visible: item.shortcutHint.length > 0
                text: item.shortcutHint
                color: Theme.muted
                font.family: "monospace"
                font.pixelSize: Theme.captionSize
                verticalAlignment: Text.AlignVCenter
            }
        }
        background: Rectangle {
            radius: Theme.radiusPreview
            color: item.highlighted ? Theme.hoverSurface : "transparent"
        }
    }

    component DarkSeparator: MenuSeparator {
        padding: 4
        contentItem: Rectangle {
            implicitHeight: 1
            color: Theme.divider
        }
    }

    component MenuTrigger: Button {
        id: trigger
        property Menu targetMenu: null
        property color ink: Theme.foreground
        implicitHeight: 24
        leftPadding: 8
        rightPadding: 8
        focusPolicy: Qt.NoFocus
        hoverEnabled: true
        onClicked: {
            if (targetMenu) {
                targetMenu.popup(trigger, 0, trigger.height + 2)
            }
        }
        contentItem: Text {
            text: trigger.text
            color: trigger.ink
            font.pixelSize: Theme.bodySize
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: Theme.radiusPreview
            color: (targetMenu && targetMenu.opened) || trigger.hovered ? Theme.hoverSurface : "transparent"
        }
    }

    Row {
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: 8
        spacing: 2

        MenuTrigger {
            text: root.controller.trKey("文件")
            targetMenu: fileMenu
        }
        MenuTrigger {
            text: root.controller.trKey("编辑")
            targetMenu: editMenu
        }
        MenuTrigger {
            text: root.controller.trKey("查看")
            targetMenu: viewMenu
        }
        MenuTrigger {
            text: root.controller.trKey("帮助")
            targetMenu: helpMenu
        }
    }

    MenuTrigger {
        objectName: "updateNotice"
        anchors.verticalCenter: parent.verticalCenter
        anchors.right: parent.right
        anchors.rightMargin: 8
        visible: root.updates !== null && root.updates.availableVersion.length > 0
        text: root.updates ? root.controller.trKey("RawLab {0} 已发布").replace("{0}", root.updates.availableVersion) : ""
        ink: hovered ? "#eeeef2" : "#b1b1bc"
        onClicked: root.releasePageRequested()
        HoverHandler { cursorShape: Qt.PointingHandCursor }
    }

    DarkMenu {
        id: fileMenu
        width: 436  // 13px 字号下德、法、西语的 .xmp 选项需要更宽以免截断
        DarkMenuItem {
            text: root.controller.trKey("打开文件夹") + "…"
            shortcutHint: "Ctrl+Shift+O"
            enabled: !root.takeoverLocked
            onTriggered: root.openFolderRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("打开照片") + "…"
            shortcutHint: "Ctrl+O"
            enabled: !root.takeoverLocked
            onTriggered: root.openFileRequested()
        }
        DarkMenuItem {
            objectName: "importFromCameraMenuItem"
            text: root.controller.trKey("从相机导入") + "…"
            shortcutHint: "Ctrl+Shift+I"
            enabled: !root.takeoverLocked
            onTriggered: root.openCameraRequested()
        }
        DarkMenuItem {
            objectName: "marksWriteXmpMenuItem"
            text: root.controller.trKey("新的星级和标记也写入 .xmp 文件")
            checkedState: root.controller.workflow && root.controller.workflow.marksWriteXmp
            enabled: !root.takeoverLocked
            onTriggered: root.controller.workflow.setMarksWriteXmp(!root.controller.workflow.marksWriteXmp)
        }
        DarkSeparator {}
        DarkMenuItem {
            text: root.controller.trKey("导出照片") + "…"
            shortcutHint: "Ctrl+Shift+E"
            enabled: root.controller.hasPhoto && !root.controller.exporting && !root.takeoverLocked
            onTriggered: root.exportRequested()
        }
        DarkMenuItem {
            objectName: "batchExportMenuItem"
            text: root.controller.trKey("批量导出") + "…"
            shortcutHint: "Ctrl+Alt+E"
            enabled: root.controller.workflow && root.controller.workflow.batchTargetCount > 0 && !root.takeoverLocked
            onTriggered: root.batchExportRequested()
        }
        DarkSeparator {}
        DarkMenuItem {
            text: root.controller.trKey("退出")
            shortcutHint: "Ctrl+Q"
            onTriggered: root.quitRequested()
        }
    }

    DarkMenu {
        id: editMenu
        width: 316  // 13px 字号下德语的导入/导出调整参数 JSON 需要更宽
        DarkMenuItem {
            objectName: "undoMenuItem"
            text: root.controller.localTools.object.undoStepText
            shortcutHint: "Ctrl+Z"
            enabled: root.controller.hasPhoto && root.controller.localTools.object.canUndoStep && !root.takeoverLocked
            onTriggered: root.controller.localTools.object.undoStep()
        }
        DarkMenuItem {
            objectName: "redoMenuItem"
            text: root.controller.redoActionText
            shortcutHint: "Ctrl+Shift+Z"
            enabled: root.controller.hasPhoto && root.controller.canRedo && !root.takeoverLocked
            onTriggered: root.controller.redo()
        }
        DarkSeparator {}
        DarkMenuItem {
            objectName: "copyAdjustmentsMenuItem"
            text: root.controller.trKey("复制调整参数") + "…"
            shortcutHint: "Ctrl+Shift+C"
            enabled: root.controller.hasPhoto && !root.takeoverLocked
            onTriggered: root.copyAdjustmentsRequested()
        }
        DarkMenuItem {
            objectName: "pasteAdjustmentsMenuItem"
            text: root.controller.trKey("粘贴调整参数")
            shortcutHint: "Ctrl+Shift+V"
            enabled: !root.takeoverLocked && root.controller.workflow && root.controller.workflow.hasClipboard && (root.selectionMode ? (root.controller.workflow.selectedPhotoCount > 0 || root.controller.hasPhoto) : root.controller.hasPhoto)
            onTriggered: {
                if (root.selectionMode) root.controller.workflow.pasteToSelectedPhotos()
                else root.controller.workflow.pasteToCurrentPhoto()
            }
        }
        DarkMenuItem {
            objectName: "importTransferJsonMenuItem"
            text: root.controller.trKey("导入调整参数 JSON…")
            enabled: root.controller.hasPhoto && !root.takeoverLocked
            onTriggered: root.importTransferJsonRequested()
        }
        DarkMenuItem {
            objectName: "exportTransferJsonMenuItem"
            text: root.controller.trKey("导出调整参数 JSON…")
            enabled: root.controller.hasPhoto && !root.takeoverLocked
            onTriggered: root.exportTransferJsonRequested()
        }
        DarkMenuItem {
            objectName: "savePresetMenuItem"
            text: root.controller.trKey("保存用户预设") + "…"
            enabled: root.controller.hasPhoto && !root.takeoverLocked
            onTriggered: root.savePresetRequested()
        }
        DarkSeparator {}
        DarkMenuItem {
            objectName: "autoAdjustMenuItem"
            text: root.controller.trKey("自动调整")
            shortcutHint: "Ctrl+U"
            enabled: root.controller.autoAdjust.canRun
            onTriggered: root.controller.autoAdjust.trigger()
        }
        DarkMenuItem {
            text: root.controller.trKey("重置全部调整")
            shortcutHint: "Ctrl+Shift+R"
            enabled: root.controller.hasPhoto && root.controller.hasModifiedAdjustments && !root.takeoverLocked
            onTriggered: root.controller.resetAdjustments()
        }
    }

    DarkMenu {
        id: viewMenu
        width: 356  // 13px 字号下西班牙语的“AI 降噪模型管理”需要更宽
        DarkMenuItem {
            text: root.controller.trKey("文件树")
            shortcutHint: "Ctrl+Alt+L"
            checkedState: root.libraryVisible
            onTriggered: root.toggleLibraryRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("调整栏")
            shortcutHint: "Ctrl+Alt+A"
            checkedState: root.inspectorVisible
            onTriggered: root.toggleInspectorRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("照片信息")
            shortcutHint: "I"
            checkedState: root.infoVisible
            enabled: root.controller.hasPhoto
            onTriggered: root.toggleInfoRequested()
        }
        DarkMenuItem {
            objectName: "cropMenuItem"
            text: root.controller.trKey("裁切与几何")
            shortcutHint: "R"
            checkedState: root.controller.cropToolActive
            enabled: root.controller.hasPhoto && !root.takeoverLocked
            onTriggered: root.toggleCropRequested()
        }
        DarkMenuItem {
            objectName: "masksMenuItem"
            text: root.controller.trKey("局部蒙版")
            checkedState: root.controller.localTools && root.controller.localTools.localMasksToolActive
            enabled: root.controller.hasPhoto && !root.takeoverLocked
            onTriggered: root.toggleMasksRequested()
        }
        DarkMenuItem {
            objectName: "spotHealMenuItem"
            text: root.controller.trKey("污点修复")
            shortcutHint: "Q"
            checkedState: root.controller.localTools && root.controller.localTools.spotHealToolActive
            enabled: root.controller.hasPhoto && !root.takeoverLocked
            onTriggered: root.toggleSpotHealRequested()
        }
        DarkMenuItem {
            objectName: "splitCompareMenuItem"
            text: root.controller.trKey("分屏对比")
            shortcutHint: "Y"
            checkedState: root.controller.loupe && root.controller.loupe.splitCompareActive
            enabled: root.controller.hasPhoto
            onTriggered: if (root.controller.loupe) root.controller.loupe.toggleSplitCompare()
        }
        DarkMenuItem {
            text: root.controller.trKey("查看调整前")
            shortcutHint: "\\"
            checkedState: root.controller.comparingBefore
            enabled: root.controller.hasPhoto
            onTriggered: root.controller.setComparingBefore(!root.controller.comparingBefore)
        }
        DarkMenuItem {
            objectName: "clippingMenuItem"
            text: root.controller.trKey("溢出警告")
            shortcutHint: "J"
            checkedState: root.controller.loupe && root.controller.loupe.clippingWarningsEnabled
            enabled: root.controller.hasPhoto
            onTriggered: if (root.controller.loupe) root.controller.loupe.toggleClippingWarnings()
        }
        DarkMenuItem {
            objectName: "focusPointMenuItem"
            text: root.controller.trKey("显示对焦点")
            shortcutHint: "Shift+F"
            checkedState: root.controller.loupe && root.controller.loupe.focusOverlayEnabled
            enabled: root.controller.hasPhoto
            onTriggered: if (root.controller.loupe) root.controller.loupe.toggleFocusOverlay()
        }
        DarkMenuItem {
            objectName: "softProofMenuItem"
            text: root.controller.trKey("软打样")
            shortcutHint: "S"
            checkedState: root.controller.loupe && root.controller.loupe.softProofEnabled
            enabled: root.controller.hasPhoto
            onTriggered: if (root.controller.loupe) root.controller.loupe.toggleSoftProof()
        }
        DarkMenuItem {
            objectName: "displayColorMenuItem"
            text: root.controller.trKey("显示色彩管理") + "…"
            onTriggered: root.openColorProfileRequested()
        }
        DarkMenuItem {
            objectName: "aiModelMenuItem"
            text: root.controller.trKey("AI 降噪模型管理") + "…"
            onTriggered: root.openAiModelRequested()
        }
        DarkMenuItem {
            objectName: "agentSettingsMenuItem"
            text: root.controller.trKey("Agent 窗口接管") + "…"
            checkedState: root.controller.agent && root.controller.agent.takeoverActive
            onTriggered: root.openAgentSettingsRequested()
        }
        DarkSeparator {}
        DarkMenuItem {
            text: root.controller.trKey("适合窗口")
            shortcutHint: "Ctrl+0"
            enabled: root.controller.hasPhoto && !root.controller.cropToolActive
            onTriggered: root.fitRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("实际像素 · 100%")
            shortcutHint: "Ctrl+1"
            enabled: root.controller.hasPhoto && !root.controller.cropToolActive
            onTriggered: root.actualSizeRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("放大")
            shortcutHint: "Ctrl++"
            enabled: root.controller.hasPhoto && !root.controller.cropToolActive
            onTriggered: root.zoomInRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("缩小")
            shortcutHint: "Ctrl+-"
            enabled: root.controller.hasPhoto && !root.controller.cropToolActive
            onTriggered: root.zoomOutRequested()
        }
        DarkSeparator {}
        DarkMenuItem {
            text: root.controller.trKey("照片四周留白")
            checkedState: root.controller.canvasMargin > 0
            onTriggered: root.toggleMarginRequested()
        }
    }

    DarkMenu {
        id: helpMenu
        DarkMenuItem {
            objectName: "shortcutsMenuItem"
            text: root.controller.trKey("快捷键参考")
            shortcutHint: "?"
            onTriggered: root.openShortcutsRequested()
        }
        DarkSeparator {}
        DarkMenuItem {
            text: root.controller.trKey("关于 RawLab")
            onTriggered: root.aboutRequested()
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: "#3b3b40"
    }
}
