import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import RawLabLinux

Window {
    id: root
    width: 1440
    height: 920
    minimumWidth: 1000
    minimumHeight: 680
    visible: true
    title: developController.hasPhoto ? ("RawLab — " + developController.fileName) : "RawLab"
    color: "#181a1e"

    property alias controller: developController
    property alias viewport: rawViewport
    property alias inspectorDock: inspectorDock
    property alias exportDialog: exportDialog
    property alias presetSaveDialog: presetSaveDialog
    property alias copyPasteScopeDialog: copyPasteScopeDialog
    property alias batchExportDialog: batchExportDialog
    property alias displayColorPopup: displayColorPopup
    property alias shortcutsDialog: shortcutsDialog
    property alias agentConfirmDialog: agentConfirmDialog
    property alias contentChangedDialog: contentChangedDialog
    property alias agentSettingsPopup: agentSettingsPopup
    property alias aiModelDialog: aiModelDialog
    property UpdateController updates: UpdateController {}

    property string workspaceMode: "editing"   // editing | selection | preview
    property string lastNonPreviewMode: "editing"
    readonly property bool compactLayout: width < 1180
    readonly property bool takeoverLocked: developController.agent && developController.agent.takeoverLocked
    onTakeoverLockedChanged: if (takeoverLocked) {
        ParameterInputGuard.cancelAll()
        if (exportDialog.opened) exportDialog.close(); if (batchExportDialog.opened) batchExportDialog.close()
        if (presetSaveDialog.opened) presetSaveDialog.close(); if (copyPasteScopeDialog.opened) copyPasteScopeDialog.close()
    }
    readonly property bool dialogOpen: openFileDialog.visible || openFolderDialog.visible || addFolderDialog.visible || importTransferJsonDialog.visible || exportTransferJsonDialog.visible || aboutPopup.opened || exportDialog.opened || presetSaveDialog.opened || copyPasteScopeDialog.opened || batchExportDialog.opened || displayColorPopup.opened || shortcutsDialog.opened || agentConfirmDialog.opened || contentChangedDialog.opened || agentSettingsPopup.opened || aiModelDialog.opened || inspectorDock.processingPopupOpen || inspectorDock.lensPickerOpen
    readonly property bool modalOpen: dialogOpen || cameraLayer.opened
    readonly property bool textInputFocused: root.activeFocusItem !== null && (root.activeFocusItem.echoMode !== undefined || root.activeFocusItem.selectByMouse !== undefined)
    // 快捷键的共同前提：没有弹窗，也没在输入框里打字；改照片的还要求没被 Agent 接管，看照片的要求照片在画面上。
    readonly property bool keysEnabled: !modalOpen && !textInputFocused
    readonly property bool editKeysEnabled: keysEnabled && !takeoverLocked
    readonly property bool viewKeysEnabled: keysEnabled && developController.hasPhoto && workspaceMode !== "selection"

    property bool libraryDocked: true
    property bool libraryDrawerOpen: false
    property bool inspectorVisible: true
    property bool infoVisible: false
    property real libraryWidth: 232
    property real inspectorWidth: 304

    onCompactLayoutChanged: libraryDrawerOpen = false
    onClosing: function(close) {
        const allow = cameraLayer.allowClose()
        if (allow) { developController.autoAdjust.cancel(); developController.localTools.exitMaskLayerIsolation(false) }
        close.accepted = allow
    }

    onActiveFocusItemChanged: if (activeFocusItem === null && active && !modalOpen) keyScope.forceActiveFocus()
    onActiveChanged: {
        if (developController.lookPreviews) {
            developController.lookPreviews.setWindowActive(active)
        }
        if (active && developController.agent) {
            developController.agent.markWindowActive()
        } else if (!active) {
            keyScope.releaseHeldKeys()
        }
    }

    readonly property bool showDockedLibrary: libraryDocked && workspaceMode !== "preview" && !compactLayout
    readonly property bool showOverlayLibrary: libraryDrawerOpen && workspaceMode !== "preview" && compactLayout
    readonly property bool libraryVisible: compactLayout ? showOverlayLibrary : showDockedLibrary
    readonly property bool showInspectorDock: inspectorVisible && workspaceMode === "editing" && developController.hasPhoto
    readonly property real effectiveInspectorWidth: compactLayout ? 280 : inspectorWidth

    function toggleLibrary() {
        if (workspaceMode === "preview") return
        if (compactLayout) libraryDrawerOpen = !libraryDrawerOpen
        else libraryDocked = !libraryDocked
    }

    // 有一侧开着就都收起，都收起了才一起展开；选片时只有文件树。
    function toggleBothSidebars() {
        if (workspaceMode === "preview") return
        const show = !libraryVisible && !showInspectorDock
        if (workspaceMode === "selection" || libraryVisible || (show && !(compactLayout && developController.hasPhoto))) toggleLibrary()
        if (workspaceMode === "editing") inspectorVisible = show
    }

    // 按筛选后的顺序看上一张、下一张，和点缩略图一样。
    function stepPhoto(delta) {
        if (!viewKeysEnabled || takeoverLocked || developController.cropToolActive ||
            developController.loupe.splitCompareActive || developController.localTools.rangeEyedropperActive) return false
        const photos = developController.folderPhotos, current = developController.currentFolderIndex
        const next = delta > 0 ? photos.find(p => p.index > current) : photos.filter(p => p.index < current).pop()
        if (next === undefined) return false
        developController.openFolderPhoto(next.index)
        return true
    }

    function setWorkspaceMode(mode) {
        if (mode === workspaceMode) return
        ParameterInputGuard.cancelAll()
        if (mode !== "editing") {
            developController.autoAdjust.cancel()
            developController.localTools.exitMaskLayerIsolation()
            if (developController.cropToolActive) developController.setCropToolActive(false)
            if (developController.localTools.activeTool !== 0) developController.localTools.deactivateTools()
        }
        libraryDrawerOpen = false
        if (mode === "preview") {
            if (workspaceMode !== "preview") {
                lastNonPreviewMode = workspaceMode
            }
            workspaceMode = "preview"
        } else if (mode === "selection") {
            workspaceMode = "selection"
            if (!compactLayout) {
                libraryDocked = true
            }
        } else {
            workspaceMode = "editing"
            inspectorVisible = true
        }
        keyScope.forceActiveFocus()
    }

    function toggleInspector() {
        if (workspaceMode === "editing" && developController.hasPhoto) inspectorVisible = !inspectorVisible
    }

    function showInspectorGroup(group) {
        setWorkspaceMode("editing")
        inspectorVisible = true
        inspectorDock.activeGroup = group
    }

    function toggleCropMode() {
        if (!developController.hasPhoto || root.takeoverLocked) return
        if (developController.cropToolActive) { developController.setCropToolActive(false); return }
        showInspectorGroup("geometry")
        developController.setCropToolActive(true)
    }

    function toggleLocalMasksMode() {
        if (!developController.hasPhoto || root.takeoverLocked) return
        if (developController.localTools.localMasksToolActive) { developController.localTools.deactivateTools(); return }
        showInspectorGroup("masks")
        developController.localTools.setActiveTool(1)
    }

    // kind：0 线性渐变，1 径向渐变，2 笔刷。再按一次同一个键退出蒙版工具。
    function toggleMaskKind(kind) {
        const tools = developController.localTools
        if (tools.localMasksToolActive && tools.selectedComponent.kind === kind) { tools.deactivateTools(); return }
        showInspectorGroup("masks")
        tools.activateComponentKind(kind)
    }

    function toggleSpotHealMode() {
        if (!developController.hasPhoto || root.takeoverLocked) return
        if (developController.localTools.spotHealToolActive) { developController.localTools.deactivateTools(); return }
        showInspectorGroup("heal")
        developController.localTools.setActiveTool(2)
    }

    function zoomByStep(multiplier) {
        if (!developController.hasPhoto) return
        const base = developController.fitMode
                     ? (rawViewport.effectiveFitScale > 0 ? rawViewport.effectiveFitScale : 1.0)
                     : developController.zoomScale
        developController.setZoomScale(base * multiplier)
    }

    // 照片跟着 area 里按下后的鼠标走。
    function dragPhoto(area, mouse) {
        developController.panBy(mouse.x - area.lastX, mouse.y - area.lastY)
        area.lastX = mouse.x
        area.lastY = mouse.y
    }

    DevelopController {
        id: developController
    }

    FolderDialog {
        id: openFolderDialog
        title: developController.trKey("打开文件夹")
        onAccepted: developController.openDirectoryUrl(selectedFolder)
    }

    FolderDialog {
        id: addFolderDialog
        title: developController.trKey("添加目录")
        onAccepted: developController.addWorkspaceFolderUrl(selectedFolder)
    }

    FileDialog {
        id: openFileDialog
        title: developController.trKey("打开照片")
        nameFilters: [
            "Photos (*.arw *.dng *.cr3 *.cr2 *.nef *.raf *.orf *.rw2 *.pef *.srw *.x3f *.jpg *.jpeg *.png *.tif *.tiff *.heic *.heif *.hif *.avif *.webp)",
            "All Files (*)"
        ]
        onAccepted: developController.openUrl(selectedFile)
    }

    FileDialog {
        id: importTransferJsonDialog
        objectName: "importTransferJsonDialog"
        fileMode: FileDialog.OpenFile
        title: developController.trKey("导入调整参数 JSON…")
        nameFilters: ["JSON (*.json)", "All Files (*)"]
        onVisibleChanged: if (visible) { developController.autoAdjust.cancel(); developController.localTools.exitMaskLayerIsolation() }
        onAccepted: developController.workflow.importTransferJsonFromUrl(selectedFile)
    }

    FileDialog {
        id: exportTransferJsonDialog
        objectName: "exportTransferJsonDialog"
        fileMode: FileDialog.SaveFile
        defaultSuffix: "json"
        title: developController.trKey("导出调整参数 JSON…")
        nameFilters: ["JSON (*.json)", "All Files (*)"]
        onAccepted: developController.workflow.exportTransferJsonToUrl(selectedFile)
    }

    Shortcut { sequence: "Ctrl+O"; enabled: root.editKeysEnabled; onActivated: openFileDialog.open() }
    Shortcut { sequence: "Ctrl+Shift+O"; enabled: root.editKeysEnabled; onActivated: openFolderDialog.open() }
    Shortcut { sequence: "Ctrl+Shift+I"; enabled: root.editKeysEnabled; onActivated: cameraLayer.open() }
    Shortcut { sequence: "Ctrl+Shift+E"; enabled: root.editKeysEnabled && developController.hasPhoto && !developController.exporting; onActivated: exportDialog.open() }
    Shortcut { sequence: "Ctrl+Alt+E"; enabled: root.editKeysEnabled && developController.workflow.batchTargetCount > 0; onActivated: batchExportDialog.open() }
    Shortcut { sequence: "Ctrl+Shift+C"; enabled: root.editKeysEnabled && developController.hasPhoto; onActivated: copyPasteScopeDialog.openForCopy() }
    Shortcut { sequence: "Ctrl+Shift+V"; enabled: root.editKeysEnabled && developController.workflow.hasClipboard && (root.workspaceMode === "selection" ? (developController.workflow.selectedPhotoCount > 0 || developController.hasPhoto) : developController.hasPhoto); onActivated: { if (root.workspaceMode === "selection") developController.workflow.pasteToSelectedPhotos(); else developController.workflow.pasteToCurrentPhoto() } }
    Shortcut { sequence: "Ctrl+U"; enabled: root.editKeysEnabled && developController.autoAdjust.canRun; onActivated: developController.autoAdjust.trigger() }
    Shortcut { sequence: "Ctrl+Shift+R"; enabled: root.editKeysEnabled && developController.hasPhoto && developController.hasModifiedAdjustments; onActivated: developController.resetAdjustments() }
    Shortcut { sequence: "Ctrl+A"; enabled: root.editKeysEnabled && root.workspaceMode === "selection"; onActivated: developController.workflow.selectAllVisible() }
    Shortcut { sequence: "Ctrl+Z"; enabled: root.editKeysEnabled && developController.hasPhoto && developController.localTools.object.canUndoStep; onActivated: developController.localTools.object.undoStep() }
    Shortcut { sequences: ["Ctrl+Shift+Z", "Ctrl+Y"]; enabled: root.editKeysEnabled && developController.hasPhoto && developController.canRedo; onActivated: developController.redo() }
    Shortcut { sequence: "G"; enabled: root.keysEnabled; onActivated: root.setWorkspaceMode("selection") }
    Shortcut { sequence: "D"; enabled: root.keysEnabled; onActivated: root.setWorkspaceMode("editing") }
    Shortcut { sequence: "F"; autoRepeat: false; enabled: root.keysEnabled && (developController.hasPhoto || root.workspaceMode === "preview"); onActivated: root.setWorkspaceMode(root.workspaceMode === "preview" ? "editing" : "preview") }
    Shortcut { sequence: "Ctrl+Alt+L"; enabled: root.keysEnabled && root.workspaceMode !== "preview"; onActivated: root.toggleLibrary() }
    Shortcut { sequence: "Ctrl+Alt+A"; enabled: root.keysEnabled; onActivated: root.toggleInspector() }
    Shortcut { sequence: "Ctrl+0"; enabled: root.viewKeysEnabled && !developController.cropToolActive; onActivated: if (!developController.fitMode) developController.toggleFitActual() }
    Shortcut { sequences: ["1", "Ctrl+1"]; enabled: root.viewKeysEnabled && !developController.cropToolActive; onActivated: developController.setActualSize() }
    Shortcut { sequence: "Z"; enabled: root.viewKeysEnabled && !developController.cropToolActive; onActivated: developController.toggleFitActual() }
    Shortcut { sequences: ["+", "=", "Ctrl++", "Ctrl+="]; enabled: root.viewKeysEnabled && !developController.cropToolActive; onActivated: root.zoomByStep(1.25) }
    Shortcut { sequences: ["-", "Ctrl+-"]; enabled: root.viewKeysEnabled && !developController.cropToolActive; onActivated: root.zoomByStep(0.8) }
    Shortcut { sequence: "R"; enabled: root.editKeysEnabled && developController.hasPhoto; onActivated: root.toggleCropMode() }
    Shortcut { sequence: "Q"; enabled: root.editKeysEnabled && developController.hasPhoto; onActivated: root.toggleSpotHealMode() }
    Shortcut { sequence: "M"; autoRepeat: false; enabled: root.editKeysEnabled && developController.hasPhoto; onActivated: root.toggleMaskKind(0) }
    Shortcut { sequence: "Shift+M"; autoRepeat: false; enabled: root.editKeysEnabled && developController.hasPhoto; onActivated: root.toggleMaskKind(1) }
    Shortcut { sequence: "K"; autoRepeat: false; enabled: root.editKeysEnabled && developController.hasPhoto; onActivated: root.toggleMaskKind(2) }
    Shortcut { sequence: "O"; enabled: root.editKeysEnabled && developController.localTools.localMasksToolActive; onActivated: developController.localTools.toggleMaskOverlay() }
    Shortcut { sequence: "["; enabled: root.editKeysEnabled && developController.localTools.activeTool !== 0; onActivated: developController.localTools.stepActiveToolRadius(false) }
    Shortcut { sequence: "]"; enabled: root.editKeysEnabled && developController.localTools.activeTool !== 0; onActivated: developController.localTools.stepActiveToolRadius(true) }
    Shortcut { sequence: "{"; enabled: root.editKeysEnabled && developController.localTools.activeTool !== 0; onActivated: developController.localTools.stepActiveToolFeather(false) }
    Shortcut { sequence: "}"; enabled: root.editKeysEnabled && developController.localTools.activeTool !== 0; onActivated: developController.localTools.stepActiveToolFeather(true) }
    Shortcut { sequence: "I"; enabled: root.viewKeysEnabled; onActivated: root.infoVisible = !root.infoVisible }
    Shortcut { sequences: ["Y", "Shift+Y"]; enabled: root.viewKeysEnabled; onActivated: developController.loupe.toggleSplitCompare() }
    Shortcut { sequence: "J"; enabled: root.viewKeysEnabled; onActivated: developController.loupe.toggleClippingWarnings() }
    Shortcut { sequence: "Shift+F"; enabled: root.viewKeysEnabled; onActivated: developController.loupe.toggleFocusOverlay() }
    Shortcut { sequence: "S"; enabled: root.viewKeysEnabled; onActivated: developController.loupe.toggleSoftProof() }
    Shortcut { sequences: ["?", "Ctrl+/"]; enabled: !root.textInputFocused && (!root.modalOpen || shortcutsDialog.opened); onActivated: shortcutsDialog.opened ? shortcutsDialog.close() : shortcutsDialog.open() }
    Shortcut { sequence: "Ctrl+Q"; onActivated: Qt.quit() }
    // 焦点停在按钮上时空格会按下它；「选择物体」开着、指针在放大的照片上时改为移动照片。
    Shortcut { sequence: "Space"; autoRepeat: false; enabled: root.keysEnabled && !keyScope.activeFocus && canvasArea.pointerOnZoomedPhoto && objectSelectOverlay.visible; onActivated: keyScope.holdSpaceFrom(root.activeFocusItem) }

    Item {
        id: keyScope
        anchors.fill: parent
        focus: true
        property bool backslashHeld: false
        property bool spaceHeld: false
        property Item focusBeforeSpace: null

        onActiveFocusChanged: if (!activeFocus) releaseHeldKeys()

        function releaseHeldKeys() {
            if (backslashHeld) {
                backslashHeld = false
                developController.setComparingBefore(false)
            }
            spaceHeld = false
            focusBeforeSpace = null
        }

        // 松开空格的按键事件要由这里收，先把焦点借过来，松开后还回去。
        function holdSpaceFrom(item) {
            forceActiveFocus()
            focusBeforeSpace = item
            spaceHeld = true
        }

        Keys.onPressed: function(event) {
            if (root.modalOpen || root.textInputFocused) return
            if (event.key === Qt.Key_Space && !event.isAutoRepeat && (developController.localTools.activeTool !== 0 || objectSelectOverlay.visible)) {
                spaceHeld = true
                event.accepted = true
            } else if (event.key === Qt.Key_Backslash && !event.isAutoRepeat) {
                backslashHeld = true
                developController.setComparingBefore(true)
                event.accepted = true
            } else if (event.key === Qt.Key_Escape) {
                if (developController.curveUi.cancelActiveDrag() ||
                    developController.localTools.maskCurve.cancelActiveDrag()) {
                    event.accepted = true
                } else if (developController.cropToolActive) {
                    developController.setCropToolActive(false)
                    event.accepted = true
                } else if (objectSelectOverlay.cancelDrag() || developController.localTools.object.cancelFromUi()) {
                    event.accepted = true
                } else if (localToolsOverlayItem.cancelActiveDrag() || developController.localTools.handleEscape()) {
                    event.accepted = true
                } else if (developController.loupe.handleEscape()) {
                    event.accepted = true
                } else if (root.showOverlayLibrary) {
                    root.libraryDrawerOpen = false
                    event.accepted = true
                } else if (root.workspaceMode === "preview") {
                    root.setWorkspaceMode(root.lastNonPreviewMode)
                    event.accepted = true
                }
            } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && !root.textInputFocused) {
                if (developController.cropToolActive) {
                    developController.setCropToolActive(false)
                    event.accepted = true
                } else if (developController.localTools.object.open) {
                    developController.localTools.object.finish()
                    event.accepted = true
                }
            } else if (event.key === Qt.Key_Tab && event.modifiers === Qt.NoModifier && root.keysEnabled) {
                if (!event.isAutoRepeat) root.toggleBothSidebars()
                event.accepted = true
            } else if ((event.key === Qt.Key_Left || event.key === Qt.Key_Right) && event.modifiers === Qt.NoModifier) {
                event.accepted = root.stepPhoto(event.key === Qt.Key_Left ? -1 : 1)
            } else if (event.key >= Qt.Key_0 && event.key <= Qt.Key_5 && (event.modifiers & ~Qt.ShiftModifier) === Qt.AltModifier) {
                // 法语键盘的数字要按住 Shift 才能打出来
                if (!event.isAutoRepeat && root.editKeysEnabled) event.accepted = developController.workflow.setRating(event.key - Qt.Key_0, root.workspaceMode === "selection")
            } else if ((event.modifiers & ~Qt.ShiftModifier) === Qt.NoModifier && !event.isAutoRepeat && root.editKeysEnabled) {
                const toSel = (root.workspaceMode === "selection")
                const wf = developController.workflow
                if (event.key >= Qt.Key_6 && event.key <= Qt.Key_9) event.accepted = wf.toggleColorLabel(["red", "yellow", "green", "blue"][event.key - Qt.Key_6], toSel)
                else if (event.modifiers !== Qt.NoModifier) return
                else if (event.key === Qt.Key_P) event.accepted = wf.togglePickFlag(toSel)
                else if (event.key === Qt.Key_X) event.accepted = wf.toggleRejectFlag(toSel)
                else if (event.key === Qt.Key_U) event.accepted = wf.clearPickFlag(toSel)
            }
        }
        Keys.onReleased: function(event) {
            if (event.key === Qt.Key_Space && !event.isAutoRepeat && spaceHeld) {
                const item = focusBeforeSpace
                spaceHeld = false
                focusBeforeSpace = null
                if (item) item.forceActiveFocus()
                event.accepted = true
            } else if (event.key === Qt.Key_Backslash && !event.isAutoRepeat && backslashHeld) {
                backslashHeld = false
                developController.setComparingBefore(false)
                event.accepted = true
            }
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // Row 0: 28 px Menu Bar
            MenuBarRow {
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                controller: developController
                updates: root.updates
                selectionMode: root.workspaceMode === "selection"
                libraryVisible: root.libraryVisible
                inspectorVisible: root.showInspectorDock
                infoVisible: root.infoVisible
                onOpenFolderRequested: openFolderDialog.open()
                onOpenFileRequested: openFileDialog.open()
                onOpenCameraRequested: cameraLayer.open()
                onExportRequested: exportDialog.open()
                onBatchExportRequested: batchExportDialog.open()
                onCopyAdjustmentsRequested: copyPasteScopeDialog.openForCopy()
                onImportTransferJsonRequested: {
                    const folder = developController.workflow.defaultTransferJsonFolderUrl()
                    if (folder.toString().length > 0) importTransferJsonDialog.currentFolder = folder
                    importTransferJsonDialog.open()
                }
                onExportTransferJsonRequested: {
                    const folder = developController.workflow.defaultTransferJsonFolderUrl()
                    const fileUrl = developController.workflow.defaultTransferJsonUrl()
                    if (folder.toString().length > 0) exportTransferJsonDialog.currentFolder = folder
                    if (fileUrl.toString().length > 0) exportTransferJsonDialog.selectedFile = fileUrl
                    exportTransferJsonDialog.open()
                }
                onSavePresetRequested: presetSaveDialog.openForNewPreset()
                onQuitRequested: Qt.quit()
                onToggleLibraryRequested: root.toggleLibrary()
                onToggleInspectorRequested: root.toggleInspector()
                onToggleInfoRequested: root.infoVisible = !root.infoVisible
                onFitRequested: if (!developController.fitMode) developController.toggleFitActual()
                onActualSizeRequested: developController.setActualSize()
                onZoomInRequested: root.zoomByStep(1.25)
                onZoomOutRequested: root.zoomByStep(0.8)
                onToggleMarginRequested: developController.setCanvasMargin(developController.canvasMargin > 0 ? 0 : 16)
                onToggleCropRequested: root.toggleCropMode()
                onToggleMasksRequested: root.toggleLocalMasksMode()
                onToggleSpotHealRequested: root.toggleSpotHealMode()
                onOpenColorProfileRequested: displayColorPopup.opened ? displayColorPopup.close() : displayColorPopup.open()
                onOpenShortcutsRequested: shortcutsDialog.open()
                onOpenAiModelRequested: aiModelDialog.open()
                onOpenAgentSettingsRequested: agentSettingsPopup.opened ? agentSettingsPopup.close() : agentSettingsPopup.open()
                onAboutRequested: aboutPopup.open()
                onReleasePageRequested: aboutPopup.openReleasePage()
            }

            // Row 1: 48 px 3-Zone Centered Vector Icon Toolbar
            ToolbarRow {
                Layout.fillWidth: true
                Layout.preferredHeight: 48
                controller: developController
                workspaceMode: root.workspaceMode
                libraryVisible: root.libraryVisible
                inspectorVisible: root.inspectorVisible
                infoVisible: root.infoVisible
                compactLayout: root.compactLayout
                onOpenFolderRequested: openFolderDialog.open()
                onToggleLibraryRequested: root.toggleLibrary()
                onModeSelected: function(mode) { root.setWorkspaceMode(mode) }
                onToggleInspectorRequested: root.toggleInspector()
                onToggleInfoRequested: root.infoVisible = !root.infoVisible
                onFitRequested: if (!developController.fitMode) developController.toggleFitActual()
                onActualSizeRequested: developController.setActualSize()
                onZoomInRequested: root.zoomByStep(1.25)
                onZoomOutRequested: root.zoomByStep(0.8)
                onToggleMarginRequested: developController.setCanvasMargin(developController.canvasMargin > 0 ? 0 : 16)
                onToggleCropRequested: root.toggleCropMode()
                onToggleMasksRequested: root.toggleLocalMasksMode()
                onToggleSpotHealRequested: root.toggleSpotHealMode()
                onExportRequested: exportDialog.open()
            }

            // Row 2: 3-Column WorkspaceBody
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true

                RowLayout {
                    anchors.fill: parent
                    spacing: 0

                    // Docked Left Library Panel (>= 1180 px)
                    LibraryDock {
                        visible: root.showDockedLibrary
                        Layout.preferredWidth: root.libraryWidth
                        Layout.fillHeight: true
                        controller: developController
                        selectionMode: root.workspaceMode === "selection"
                        onOpenFolderRequested: openFolderDialog.open()
                        onAddFolderRequested: addFolderDialog.open()
                    }

                    DockSplitter {
                        objectName: "librarySplitter"
                        visible: root.showDockedLibrary
                        Layout.fillHeight: true
                        panelWidth: root.libraryWidth
                        minimumWidth: 200
                        maximumWidth: 288
                        onResized: function(width) { root.libraryWidth = width }
                    }

                    // Center Canvas / Selection / Welcome Area
                    Rectangle {
                        id: canvasArea
                        objectName: "editorCanvasArea"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        color: "#1c1c1e"
                        clip: true

                        readonly property bool pointerOnZoomedPhoto: !developController.fitMode && canvasHover.hovered &&
                            rawViewport.targetImageRect.x <= canvasHover.point.position.x && canvasHover.point.position.x < rawViewport.targetImageRect.right &&
                            rawViewport.targetImageRect.y <= canvasHover.point.position.y && canvasHover.point.position.y < rawViewport.targetImageRect.bottom
                        HoverHandler { id: canvasHover }

                        RawViewportItem {
                            id: rawViewport
                            anchors.fill: parent
                            visible: developController.hasPhoto && root.workspaceMode !== "selection"
                            Component.onCompleted: developController.attachViewport(rawViewport)
                        }

                        MouseArea {
                            id: panArea
                            anchors.fill: parent
                            visible: developController.hasPhoto && root.workspaceMode !== "selection" && !developController.cropToolActive
                            acceptedButtons: Qt.LeftButton
                            property real lastX: 0
                            property real lastY: 0

                            onPressed: function(mouse) {
                                keyScope.forceActiveFocus()
                                lastX = mouse.x
                                lastY = mouse.y
                            }
                            onPositionChanged: function(mouse) {
                                if (pressed) root.dragPhoto(panArea, mouse)
                            }
                            onDoubleClicked: {
                                if (developController.hasPhoto) {
                                    developController.toggleFitActual()
                                }
                            }
                        }

                        WheelHandler {
                            enabled: developController.hasPhoto && root.workspaceMode !== "selection" && !developController.cropToolActive
                            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                            onWheel: function(event) {
                                if (!developController.hasPhoto || event.angleDelta.y === 0) {
                                    return
                                }
                                const factor = event.angleDelta.y > 0 ? 1.12 : (1.0 / 1.12)
                                const base = developController.fitMode
                                             ? (rawViewport.effectiveFitScale > 0 ? rawViewport.effectiveFitScale : 1.0)
                                             : developController.zoomScale
                                developController.zoomAt(
                                    base * factor,
                                    event.x,
                                    event.y,
                                    canvasArea.width,
                                    canvasArea.height
                                )
                            }
                        }

                        // AF Focus Point Overlay (Shift+F)
                        FocusPointOverlay {
                            anchors.fill: rawViewport
                            z: 3
                            visible: developController.hasPhoto && root.workspaceMode !== "selection" &&
                                     !developController.cropToolActive && developController.loupe.focusOverlayEnabled
                            controller: developController
                            imageBounds: rawViewport.targetImageRect
                        }

                        // Interactive Local Masks & Spot Heal Overlay
                        LocalToolsOverlayItem {
                            id: localToolsOverlayItem
                            objectName: "localToolsOverlayItem"
                            anchors.fill: rawViewport
                            z: 4
                            visible: developController.hasPhoto && root.workspaceMode === "editing" &&
                                     !root.takeoverLocked && !developController.cropToolActive &&
                                     developController.localTools.activeTool !== 0 &&
                                     !developController.localTools.object.open
                            controller: developController
                            imageBounds: rawViewport.targetImageRect
                            spacePanActive: keyScope.spaceHeld
                        }

                        // Select Object mask overlay (separate item to avoid repainting 2048px bitmap during drag)
                        ObjectSelectMaskItem {
                            id: objectSelectMaskItem
                            objectName: "objectSelectMaskItem"
                            anchors.fill: rawViewport
                            z: 4
                            visible: developController.hasPhoto && root.workspaceMode === "editing" &&
                                     !root.takeoverLocked && !developController.cropToolActive &&
                                     developController.localTools.object.open
                            controller: developController
                            imageBounds: rawViewport.targetImageRect
                        }

                        // Select Object interactive box & point marks overlay
                        ObjectSelectOverlay {
                            id: objectSelectOverlay
                            objectName: "objectSelectOverlay"
                            anchors.fill: rawViewport
                            z: 4
                            visible: objectSelectMaskItem.visible
                            controller: developController
                            imageBounds: rawViewport.targetImageRect
                            spacePanActive: keyScope.spaceHeld
                            onInteractionStarted: keyScope.forceActiveFocus()
                            // 打开工具前可能正在输入框里打字，不收回焦点的话空格会打进去。
                            onVisibleChanged: if (visible) keyScope.forceActiveFocus()
                        }

                        // Interactive Geometry Crop & Straighten Overlay
                        CropOverlayItem {
                            id: cropOverlayItem
                            objectName: "cropOverlayItem"
                            anchors.fill: rawViewport
                            z: 5
                            visible: developController.hasPhoto && root.workspaceMode === "editing" && developController.cropToolActive
                            controller: developController
                            imageBounds: rawViewport.targetImageRect
                        }

                        // Before / After Split-View Divider & Badges (Y)
                        SplitCompareOverlay {
                            anchors.fill: rawViewport
                            z: 6
                            visible: developController.hasPhoto && root.workspaceMode !== "selection" &&
                                     !developController.cropToolActive && developController.localTools.activeTool === 0 &&
                                     developController.loupe.splitCompareActive &&
                                     rawViewport.targetImageRect.width > 4 && rawViewport.targetImageRect.height > 4
                            controller: developController
                            imageBounds: rawViewport.targetImageRect
                        }

                        // 按住鼠标中键拖动照片，压在各种画布工具上面；平时只收中键，别的键和悬停照旧交给下面。
                        MouseArea {
                            id: middlePanArea
                            anchors.fill: rawViewport
                            z: 6
                            visible: panArea.visible
                            acceptedButtons: panning ? Qt.AllButtons : Qt.MiddleButton
                            cursorShape: panning ? Qt.ClosedHandCursor : undefined
                            property bool panning: false
                            property real lastX: 0
                            property real lastY: 0

                            onPressed: function(mouse) {
                                if (panning) return
                                if (mouse.buttons !== Qt.MiddleButton) { mouse.accepted = false; return }
                                lastX = mouse.x
                                lastY = mouse.y
                                panning = true
                            }
                            onPositionChanged: function(mouse) { if (panning) root.dragPhoto(middlePanArea, mouse) }
                            onReleased: function(mouse) { if (mouse.button === Qt.MiddleButton) panning = false }
                            onCanceled: panning = false
                            onVisibleChanged: if (!visible) panning = false
                            // 按着滚轮拖动时难免带动它，这时不缩放。
                            onWheel: function(wheel) { wheel.accepted = panning }
                            Connections {
                                target: root
                                function onActiveChanged() { if (!root.active) middlePanArea.panning = false }
                            }
                        }

                        ObjectSelectPanTip {
                            z: 7
                            width: Math.min(implicitWidth, canvasArea.width - 24)
                            anchors.horizontalCenter: parent.horizontalCenter
                            // 顶上可能还有别的提示，排在它们下面。
                            y: {
                                let top = 12
                                for (const notice of [softProofBanner, agentTakeoverBanner, aiCanvasStatus, photoInfoCard]) {
                                    if (notice.visible && notice.x < x + width && notice.x + notice.width > x && notice.y < top + height + 8)
                                        top = Math.max(top, notice.y + notice.height + 8)
                                }
                                return top
                            }
                            visible: objectSelectOverlay.visible && developController.localTools.object.panTipVisible
                            controller: developController
                        }

                        // Soft-Proofing Top-Center Canvas Banner (S)
                        SoftProofBanner {
                            id: softProofBanner
                            anchors.top: parent.top
                            anchors.topMargin: 12
                            anchors.horizontalCenter: parent.horizontalCenter
                            z: 9
                            visible: developController.hasPhoto && root.workspaceMode !== "selection" &&
                                     developController.loupe.softProofEnabled
                            controller: developController
                        }

                        // Agent Window Takeover Status / Baseline Restore Banner
                        AgentTakeoverBanner {
                            id: agentTakeoverBanner
                            anchors.top: parent.top
                            anchors.topMargin: softProofBanner.visible ? (softProofBanner.height + 20) : 12
                            anchors.horizontalCenter: parent.horizontalCenter
                            z: 10
                            controller: developController
                        }

                        AiCanvasStatus {
                            id: aiCanvasStatus
                            anchors.horizontalCenter: parent.horizontalCenter
                            y: developController.frameEpoch > 0 ? 56 : (parent.height - height) / 2
                            z: 7
                            visible: developController.ai.previewBlocked && root.workspaceMode !== "selection"
                            controller: developController
                            onManageModelRequested: aiModelDialog.open()
                        }

                        // Select mode contact sheet & empty notice
                        SelectionContactSheet {
                            anchors.fill: parent
                            visible: root.workspaceMode === "selection"
                            controller: developController
                            onOpenFolderRequested: openFolderDialog.open()
                            onPhotoDoubleClicked: root.setWorkspaceMode("editing")
                            onCopyScopeRequested: copyPasteScopeDialog.openForCopy()
                            onSyncScopeRequested: copyPasteScopeDialog.openForSync()
                            onBatchExportRequested: batchExportDialog.open()
                            onFocusCanvasRequested: keyScope.forceActiveFocus()
                        }

                        // Empty Welcome View
                        WelcomeView {
                            anchors.fill: parent
                            visible: root.workspaceMode !== "selection" && !developController.hasPhoto && developController.errorMessage.length === 0
                            controller: developController
                            onOpenFolderRequested: openFolderDialog.open()
                            onOpenFileRequested: openFileDialog.open()
                            onOpenCameraRequested: cameraLayer.open()
                        }

                        // Floating EXIF Photo Info HUD Card (I)
                        ExifInfoCard {
                            id: photoInfoCard
                            visible: root.infoVisible && developController.hasPhoto && root.workspaceMode !== "selection"
                            anchors.top: parent.top
                            anchors.left: parent.left
                            anchors.margins: 14
                            z: 8
                            controller: developController
                            onCloseRequested: root.infoVisible = false
                        }

                        // Non-blocking external edit conflict banner
                        ExternalReloadBanner {
                            id: externalReloadBanner
                            anchors.bottom: parent.bottom
                            anchors.bottomMargin: errorBanner.visible ? (errorBanner.height + 26) : 16
                            anchors.horizontalCenter: parent.horizontalCenter
                            z: 10
                            controller: developController
                        }

                        // Edit store recovery notice banner
                        StoreRecoveryBanner {
                            id: storeRecoveryBanner
                            anchors.bottom: parent.bottom
                            anchors.bottomMargin: (externalReloadBanner.visible ? (externalReloadBanner.height + 10) : 0) +
                                                  (errorBanner.visible ? (errorBanner.height + 26) : 16)
                            anchors.horizontalCenter: parent.horizontalCenter
                            z: 10
                            controller: developController
                        }

                        // CanvasErrorBanner
                        Rectangle {
                            id: errorBanner
                            objectName: "canvasErrorBanner"
                            visible: root.workspaceMode !== "selection" &&
                                     developController.errorMessage.length > 0 &&
                                     !developController.busy &&
                                     !(developController.ai && developController.ai.requested && developController.ai.working)
                            anchors.bottom: parent.bottom
                            anchors.bottomMargin: 16
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: Math.min(parent.width - 32, errorRow.implicitWidth + 24)
                            height: Math.max(38, errorRow.implicitHeight + 16)
                            radius: 8
                            color: "#d923252a"
                            border.width: 1
                            border.color: "#ffb09b"

                            MouseArea {
                                anchors.fill: parent
                                z: -1
                                acceptedButtons: Qt.AllButtons
                            }

                            HoverHandler { id: errorHover }
                            ToolTip.visible: errorHover.hovered
                            ToolTip.delay: 300
                            ToolTip.text: developController.errorMessage
                            Accessible.role: Accessible.AlertMessage
                            Accessible.name: errorText.text
                            Accessible.description: developController.errorMessage

                            RowLayout {
                                id: errorRow
                                anchors.fill: parent
                                anchors.leftMargin: 12
                                anchors.rightMargin: 10
                                spacing: 8

                                EditorIcon {
                                    Layout.preferredWidth: 15
                                    Layout.preferredHeight: 15
                                    kind: "Clipping"
                                    color: "#ffb09b"
                                }

                                Text {
                                    id: errorText
                                    objectName: "canvasErrorText"
                                    Layout.fillWidth: true
                                    readonly property string unreadEdits: developController.trKey("无法读取已保存的调整，原有记录未被覆盖。")
                                    text: (developController.errorMessage === unreadEdits || developController.autoAdjust.hasError)
                                        ? developController.errorMessage
                                        : (developController.frameEpoch > 0 ? developController.trKey("预览未更新") : developController.trKey("操作失败"))
                                    color: "#eeeef2"
                                    font.pixelSize: 12
                                    font.weight: Font.Medium
                                    elide: Text.ElideRight
                                    verticalAlignment: Text.AlignVCenter
                                }

                                Button {
                                    id: errorRetryButton
                                    objectName: "canvasErrorRetryButton"
                                    visible: developController.hasPhoto
                                    implicitHeight: 24
                                    leftPadding: 10
                                    rightPadding: 10
                                    focusPolicy: Qt.NoFocus
                                    text: developController.trKey("重试")
                                    onClicked: developController.retryPreview()

                                    contentItem: Text {
                                        text: parent.text
                                        color: "#252110"
                                        font.pixelSize: 11
                                        font.weight: Font.DemiBold
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    background: Rectangle {
                                        radius: 4
                                        color: parent.hovered ? "#f7da6b" : "#f2ce48"
                                    }
                                }
                            }
                        }

                        // Drag & Drop File or Folder
                        DropArea {
                            id: fileDropArea
                            anchors.fill: parent
                            enabled: !root.takeoverLocked
                            keys: ["text/uri-list"]
                            onDropped: function(drop) {
                                if (drop.hasUrls && drop.urls.length > 0) {
                                    developController.openUrl(drop.urls[0])
                                }
                            }
                        }

                        Rectangle {
                            anchors.fill: parent
                            anchors.margins: 2
                            color: "transparent"
                            border.width: fileDropArea.containsDrag ? 1 : 0
                            border.color: "#f2ce48"
                        }

                        // Compact (< 1180 px) Overlay Library Drawer (covers canvas only, not right inspector)
                        Rectangle {
                            visible: root.showOverlayLibrary
                            anchors.fill: parent
                            color: "#8c23252a"
                            z: 20

                            MouseArea {
                                anchors.fill: parent
                                onClicked: root.libraryDrawerOpen = false
                            }

                            LibraryDock {
                                objectName: "libraryOverlayDrawer"
                                anchors.left: parent.left
                                anchors.top: parent.top
                                anchors.bottom: parent.bottom
                                width: 264
                                controller: developController
                                selectionMode: root.workspaceMode === "selection"
                                onOpenFolderRequested: openFolderDialog.open()
                                onAddFolderRequested: addFolderDialog.open()

                                Rectangle {
                                    anchors.right: parent.right
                                    anchors.top: parent.top
                                    anchors.bottom: parent.bottom
                                    width: 1
                                    color: "#444449"
                                }
                            }
                        }
                    }

                    DockSplitter {
                        objectName: "inspectorSplitter"
                        visible: root.showInspectorDock && !root.compactLayout
                        Layout.fillHeight: true
                        panelOnLeft: false
                        panelWidth: root.inspectorWidth
                        minimumWidth: 280
                        maximumWidth: 360
                        onResized: function(width) { root.inspectorWidth = width }
                    }

                    // Right Inspector Panel (304 px default; locked 280 px < 1180 px)
                    InspectorDock {
                        id: inspectorDock
                        visible: root.showInspectorDock
                        Layout.preferredWidth: root.effectiveInspectorWidth
                        Layout.fillHeight: true
                        controller: developController
                        editingModeActive: root.workspaceMode === "editing"
                        onPopupClosed: keyScope.forceActiveFocus()
                        onSavePresetRequested: presetSaveDialog.openForNewPreset()
                        onManageAiModelRequested: aiModelDialog.open()

                        Rectangle {
                            visible: root.compactLayout
                            anchors.left: parent.left
                            anchors.top: parent.top
                            anchors.bottom: parent.bottom
                            width: 1
                            color: "#444449"
                        }
                    }
                }
            }

            // Row 3: 40 px Bottom Status Bar
            StatusBarRow {
                Layout.fillWidth: true
                Layout.preferredHeight: 40
                controller: developController
                onAgentPillClicked: agentSettingsPopup.opened ? agentSettingsPopup.close() : agentSettingsPopup.open()
                onColorPillClicked: displayColorPopup.opened ? displayColorPopup.close() : displayColorPopup.open()
            }
        }
    }

    AgentTakeoverConfirmDialog {
        id: agentConfirmDialog
        anchors.centerIn: Overlay.overlay
        controller: developController
        onClosed: keyScope.forceActiveFocus()
    }

    PhotoContentChangedDialog {
        id: contentChangedDialog
        anchors.centerIn: Overlay.overlay
        controller: developController
        onClosed: keyScope.forceActiveFocus()
    }

    AgentSettingsPopup {
        id: agentSettingsPopup
        x: Math.max(12, root.width - width - 16)
        y: Math.max(84, root.height - implicitHeight - 48)
        controller: developController
        onClosed: keyScope.forceActiveFocus()
    }

    DisplayColorPopup {
        id: displayColorPopup
        x: Math.max(12, root.width - width - 16)
        y: Math.max(84, root.height - implicitHeight - 48)
        controller: developController
        onClosed: keyScope.forceActiveFocus()
    }

    AiModelDialog {
        id: aiModelDialog
        anchors.centerIn: Overlay.overlay
        controller: developController
        onClosed: if (!root.modalOpen) keyScope.forceActiveFocus()
    }

    ShortcutsDialog {
        id: shortcutsDialog
        anchors.centerIn: Overlay.overlay
        controller: developController
        onClosed: keyScope.forceActiveFocus()
    }

    ExportDialog { id: exportDialog; anchors.centerIn: Overlay.overlay; controller: developController; onAboutToShow: ParameterInputGuard.commitAll(); onClosed: keyScope.forceActiveFocus() }

    PresetSaveDialog { id: presetSaveDialog; anchors.centerIn: Overlay.overlay; controller: developController; onClosed: keyScope.forceActiveFocus() }

    CopyPasteScopeDialog { id: copyPasteScopeDialog; anchors.centerIn: Overlay.overlay; controller: developController; onClosed: keyScope.forceActiveFocus() }

    BatchExportDialog {
        id: batchExportDialog; anchors.centerIn: Overlay.overlay; controller: developController
        onAboutToShow: ParameterInputGuard.commitAll()
        onManageAiModelRequested: aiModelDialog.open()
        onClosed: keyScope.forceActiveFocus()
    }

    CameraLayer {
        id: cameraLayer
        strings: developController
        canOpenPhotos: !root.takeoverLocked
        editorBusy: root.dialogOpen || developController.cropToolActive || developController.localTools.activeTool !== 0 || developController.ai.phase === AiDenoiseController.Preparing
        onOpenedChanged: if (opened) { developController.autoAdjust.cancel(); developController.localTools.exitMaskLayerIsolation() }
        onOpenPhotoRequested: function(path) { root.setWorkspaceMode("editing"); developController.openFile(path) }
        onClosed: keyScope.forceActiveFocus()
    }

    AboutPopup {
        id: aboutPopup
        anchors.centerIn: Overlay.overlay
        controller: developController
        updates: root.updates
        onClosed: keyScope.forceActiveFocus()
    }
}
