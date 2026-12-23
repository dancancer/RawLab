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
    property alias agentSettingsPopup: agentSettingsPopup
    property alias aiModelDialog: aiModelDialog

    property string workspaceMode: "editing"   // editing | selection | preview
    property string lastNonPreviewMode: "editing"
    readonly property bool compactLayout: width < 1180
    readonly property bool takeoverLocked: developController.agent && developController.agent.takeoverLocked
    onTakeoverLockedChanged: if (takeoverLocked) {
        if (exportDialog.opened) exportDialog.close(); if (batchExportDialog.opened) batchExportDialog.close()
        if (presetSaveDialog.opened) presetSaveDialog.close(); if (copyPasteScopeDialog.opened) copyPasteScopeDialog.close()
    }
    readonly property bool modalOpen: aboutPopup.opened || exportDialog.opened || presetSaveDialog.opened || copyPasteScopeDialog.opened || batchExportDialog.opened || displayColorPopup.opened || shortcutsDialog.opened || agentConfirmDialog.opened || agentSettingsPopup.opened || aiModelDialog.opened || inspectorDock.processingPopupOpen || inspectorDock.lensPickerOpen
    readonly property bool textInputFocused: root.activeFocusItem !== null && (root.activeFocusItem.echoMode !== undefined || root.activeFocusItem.selectByMouse !== undefined)

    property bool libraryDocked: true
    property bool libraryDrawerOpen: false
    property bool inspectorVisible: true
    property bool infoVisible: false
    property real libraryWidth: 232
    property real inspectorWidth: 304

    onCompactLayoutChanged: libraryDrawerOpen = false

    onActiveChanged: {
        if (active && developController.agent) {
            developController.agent.markWindowActive()
        } else if (!active) {
            if (keyScope.backslashHeld) {
                keyScope.backslashHeld = false
                developController.setComparingBefore(false)
            }
            keyScope.spaceHeld = false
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

    function setWorkspaceMode(mode) {
        if (mode === workspaceMode) {
            return
        }
        if (mode !== "editing") {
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

    function toggleCropMode() {
        if (!developController.hasPhoto || root.takeoverLocked) return
        if (developController.cropToolActive) { developController.setCropToolActive(false); return }
        setWorkspaceMode("editing")
        inspectorVisible = true
        inspectorDock.activeGroup = "geometry"
        developController.setCropToolActive(true)
    }

    function toggleLocalMasksMode() {
        if (!developController.hasPhoto || root.takeoverLocked) return
        if (developController.localTools.localMasksToolActive) { developController.localTools.deactivateTools(); return }
        setWorkspaceMode("editing")
        inspectorVisible = true
        inspectorDock.activeGroup = "masks"
        developController.localTools.setActiveTool(1)
    }

    function toggleSpotHealMode() {
        if (!developController.hasPhoto || root.takeoverLocked) return
        if (developController.localTools.spotHealToolActive) { developController.localTools.deactivateTools(); return }
        setWorkspaceMode("editing")
        inspectorVisible = true
        inspectorDock.activeGroup = "heal"
        developController.localTools.setActiveTool(2)
    }

    function zoomByStep(multiplier) {
        if (!developController.hasPhoto) return
        const base = developController.fitMode
                     ? (rawViewport.effectiveFitScale > 0 ? rawViewport.effectiveFitScale : 1.0)
                     : developController.zoomScale
        developController.setZoomScale(base * multiplier)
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

    Shortcut { sequence: "Ctrl+O"; enabled: !root.modalOpen && !root.takeoverLocked; onActivated: openFolderDialog.open() }
    Shortcut { sequence: "Ctrl+Shift+O"; enabled: !root.modalOpen && !root.takeoverLocked; onActivated: openFileDialog.open() }
    Shortcut { sequence: "Ctrl+Shift+E"; enabled: !root.modalOpen && !root.takeoverLocked && developController.hasPhoto && !developController.exporting; onActivated: exportDialog.open() }
    Shortcut { sequence: "Ctrl+Alt+E"; enabled: !root.modalOpen && !root.takeoverLocked && developController.workflow.batchTargetCount > 0; onActivated: batchExportDialog.open() }
    Shortcut { sequence: "Ctrl+Shift+C"; enabled: !root.modalOpen && !root.takeoverLocked && developController.hasPhoto; onActivated: copyPasteScopeDialog.openForCopy() }
    Shortcut { sequence: "Ctrl+Shift+V"; enabled: !root.modalOpen && !root.takeoverLocked && developController.workflow.hasClipboard && (root.workspaceMode === "selection" ? (developController.workflow.selectedPhotoCount > 0 || developController.hasPhoto) : developController.hasPhoto); onActivated: { if (root.workspaceMode === "selection") developController.workflow.pasteToSelectedPhotos(); else developController.workflow.pasteToCurrentPhoto() } }
    Shortcut { sequence: "Ctrl+A"; enabled: !root.modalOpen && !root.textInputFocused && !root.takeoverLocked && root.workspaceMode === "selection"; onActivated: developController.workflow.selectAllVisible() }
    Shortcut { sequence: "Ctrl+Z"; enabled: !root.modalOpen && !root.textInputFocused && !root.takeoverLocked && developController.hasPhoto && developController.canUndo; onActivated: developController.undo() }
    Shortcut { sequence: "Ctrl+Shift+Z"; enabled: !root.modalOpen && !root.textInputFocused && !root.takeoverLocked && developController.hasPhoto && developController.canRedo; onActivated: developController.redo() }
    Shortcut { sequence: "Ctrl+Y"; enabled: !root.modalOpen && !root.textInputFocused && !root.takeoverLocked && developController.hasPhoto && developController.canRedo; onActivated: developController.redo() }
    Shortcut { sequence: "Ctrl+Alt+L"; enabled: !root.modalOpen && root.workspaceMode !== "preview"; onActivated: root.toggleLibrary() }
    Shortcut { sequence: "Ctrl+Alt+A"; enabled: !root.modalOpen && root.workspaceMode === "editing" && developController.hasPhoto; onActivated: root.inspectorVisible = !root.inspectorVisible }
    Shortcut { sequence: "Ctrl+0"; enabled: !root.modalOpen && !developController.cropToolActive; onActivated: { if (!developController.fitMode) developController.toggleFitActual() } }
    Shortcut { sequence: "Ctrl+1"; enabled: !root.modalOpen && !developController.cropToolActive; onActivated: { if (developController.hasPhoto) developController.setActualSize() } }
    Shortcut { sequence: "Z"; enabled: !root.modalOpen && !root.textInputFocused && !developController.cropToolActive; onActivated: { if (developController.hasPhoto) developController.toggleFitActual() } }
    Shortcut { sequence: "Ctrl++"; enabled: !root.modalOpen && !developController.cropToolActive; onActivated: root.zoomByStep(1.25) }
    Shortcut { sequence: "Ctrl+="; enabled: !root.modalOpen && !developController.cropToolActive; onActivated: root.zoomByStep(1.25) }
    Shortcut { sequence: "Ctrl+-"; enabled: !root.modalOpen && !developController.cropToolActive; onActivated: root.zoomByStep(0.8) }
    Shortcut { sequence: "C"; enabled: !root.modalOpen && !root.textInputFocused && !root.takeoverLocked && developController.hasPhoto; onActivated: root.toggleCropMode() }
    Shortcut { sequence: "M"; enabled: !root.modalOpen && !root.textInputFocused && !root.takeoverLocked && developController.hasPhoto; onActivated: root.toggleLocalMasksMode() }
    Shortcut { sequence: "Q"; enabled: !root.modalOpen && !root.textInputFocused && !root.takeoverLocked && developController.hasPhoto; onActivated: root.toggleSpotHealMode() }
    Shortcut { sequence: "O"; enabled: !root.modalOpen && !root.textInputFocused && !root.takeoverLocked && developController.localTools.localMasksToolActive; onActivated: developController.localTools.toggleMaskOverlay() }
    Shortcut { sequence: "["; enabled: !root.modalOpen && !root.textInputFocused && !root.takeoverLocked && developController.localTools.activeTool !== 0; onActivated: developController.localTools.stepActiveToolRadius(false) }
    Shortcut { sequence: "]"; enabled: !root.modalOpen && !root.textInputFocused && !root.takeoverLocked && developController.localTools.activeTool !== 0; onActivated: developController.localTools.stepActiveToolRadius(true) }
    Shortcut { sequence: "{"; enabled: !root.modalOpen && !root.textInputFocused && !root.takeoverLocked && developController.localTools.activeTool !== 0; onActivated: developController.localTools.stepActiveToolFeather(false) }
    Shortcut { sequence: "}"; enabled: !root.modalOpen && !root.textInputFocused && !root.takeoverLocked && developController.localTools.activeTool !== 0; onActivated: developController.localTools.stepActiveToolFeather(true) }
    Shortcut { sequence: "I"; enabled: !root.modalOpen && !root.textInputFocused; onActivated: { if (developController.hasPhoto) root.infoVisible = !root.infoVisible } }
    Shortcut { sequence: "Y"; enabled: !root.modalOpen && !root.textInputFocused && developController.hasPhoto && root.workspaceMode !== "selection"; onActivated: developController.loupe.toggleSplitCompare() }
    Shortcut { sequence: "J"; enabled: !root.modalOpen && !root.textInputFocused && developController.hasPhoto && root.workspaceMode !== "selection"; onActivated: developController.loupe.toggleClippingWarnings() }
    Shortcut { sequence: "F"; enabled: !root.modalOpen && !root.textInputFocused && developController.hasPhoto && root.workspaceMode !== "selection"; onActivated: developController.loupe.toggleFocusOverlay() }
    Shortcut { sequence: "S"; enabled: !root.modalOpen && !root.textInputFocused && developController.hasPhoto && root.workspaceMode !== "selection"; onActivated: developController.loupe.toggleSoftProof() }
    Shortcut { sequence: "?"; enabled: !root.textInputFocused && (!root.modalOpen || shortcutsDialog.opened); onActivated: shortcutsDialog.opened ? shortcutsDialog.close() : shortcutsDialog.open() }
    Shortcut { sequence: "Ctrl+/"; enabled: !root.textInputFocused && (!root.modalOpen || shortcutsDialog.opened); onActivated: shortcutsDialog.opened ? shortcutsDialog.close() : shortcutsDialog.open() }
    Shortcut { sequence: "Ctrl+Q"; onActivated: Qt.quit() }

    Item {
        id: keyScope
        anchors.fill: parent
        focus: true
        property bool backslashHeld: false
        property bool spaceHeld: false

        onActiveFocusChanged: {
            if (!activeFocus) {
                if (backslashHeld) {
                    backslashHeld = false
                    developController.setComparingBefore(false)
                }
                spaceHeld = false
            }
        }

        Keys.onPressed: function(event) {
            if (root.modalOpen) return
            if (event.key === Qt.Key_Space && !event.isAutoRepeat && developController.localTools.activeTool !== 0) {
                spaceHeld = true
                event.accepted = true
            } else if (event.key === Qt.Key_Backslash && !event.isAutoRepeat) {
                backslashHeld = true
                developController.setComparingBefore(true)
                event.accepted = true
            } else if (event.key === Qt.Key_Escape) {
                if (developController.cropToolActive) {
                    developController.setCropToolActive(false)
                    event.accepted = true
                } else if (developController.localTools.handleEscape()) {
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
            } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && developController.cropToolActive) {
                developController.setCropToolActive(false)
                event.accepted = true
            } else if (event.modifiers === Qt.NoModifier && !event.isAutoRepeat && !root.textInputFocused && !root.takeoverLocked) {
                const toSel = (root.workspaceMode === "selection")
                const wf = developController.workflow
                if (event.key >= Qt.Key_0 && event.key <= Qt.Key_5) {
                    event.accepted = wf.setRating(event.key - Qt.Key_0, toSel)
                } else if (event.key === Qt.Key_P) {
                    event.accepted = wf.togglePickFlag(toSel)
                } else if (event.key === Qt.Key_X) {
                    event.accepted = wf.toggleRejectFlag(toSel)
                } else if (event.key === Qt.Key_U) {
                    event.accepted = wf.clearPickFlag(toSel)
                } else if (event.key === Qt.Key_6) {
                    event.accepted = wf.toggleColorLabel("red", toSel)
                } else if (event.key === Qt.Key_7) {
                    event.accepted = wf.toggleColorLabel("yellow", toSel)
                } else if (event.key === Qt.Key_8) {
                    event.accepted = wf.toggleColorLabel("green", toSel)
                } else if (event.key === Qt.Key_9) {
                    event.accepted = wf.toggleColorLabel("blue", toSel)
                }
            }
        }
        Keys.onReleased: function(event) {
            if (event.key === Qt.Key_Space && !event.isAutoRepeat && spaceHeld) {
                spaceHeld = false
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
                selectionMode: root.workspaceMode === "selection"
                libraryVisible: root.libraryVisible
                inspectorVisible: root.showInspectorDock
                infoVisible: root.infoVisible
                onOpenFolderRequested: openFolderDialog.open()
                onOpenFileRequested: openFileDialog.open()
                onExportRequested: exportDialog.open()
                onBatchExportRequested: batchExportDialog.open()
                onCopyAdjustmentsRequested: copyPasteScopeDialog.openForCopy()
                onSavePresetRequested: presetSaveDialog.openForNewPreset()
                onQuitRequested: Qt.quit()
                onToggleLibraryRequested: root.toggleLibrary()
                onToggleInspectorRequested: {
                    if (root.workspaceMode === "editing" && developController.hasPhoto) {
                        root.inspectorVisible = !root.inspectorVisible
                    }
                }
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
                onToggleInspectorRequested: {
                    if (root.workspaceMode === "editing" && developController.hasPhoto) {
                        root.inspectorVisible = !root.inspectorVisible
                    }
                }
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

                    // 5 px draggable left splitter
                    Item {
                        visible: root.showDockedLibrary
                        Layout.preferredWidth: 5
                        Layout.fillHeight: true

                        Rectangle {
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 1
                            height: parent.height
                            color: "#444449"
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.SizeHorCursor
                            property real startX: 0
                            property real startWidth: 232
                            onPressed: function(mouse) {
                                startX = mapToItem(root.contentItem, mouse.x, 0).x
                                startWidth = root.libraryWidth
                            }
                            onPositionChanged: function(mouse) {
                                if (pressed) {
                                    const curX = mapToItem(root.contentItem, mouse.x, 0).x
                                    root.libraryWidth = Math.max(200, Math.min(288, startWidth + (curX - startX)))
                                }
                            }
                        }
                    }

                    // Center Canvas / Selection / Welcome Area
                    Rectangle {
                        id: canvasArea
                        objectName: "editorCanvasArea"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        color: "#1c1c1e"
                        clip: true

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
                                if (pressed && !developController.fitMode) {
                                    developController.panBy(mouse.x - lastX, mouse.y - lastY)
                                    lastX = mouse.x
                                    lastY = mouse.y
                                }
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

                        // AF Focus Point Overlay (F)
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
                                     developController.localTools.activeTool !== 0
                            controller: developController
                            imageBounds: rawViewport.targetImageRect
                            spacePanActive: keyScope.spaceHeld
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
                        }

                        // Floating EXIF Photo Info HUD Card (I)
                        ExifInfoCard {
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

                        // CanvasErrorBanner
                        Rectangle {
                            id: errorBanner
                            visible: developController.errorMessage.length > 0
                            anchors.bottom: parent.bottom
                            anchors.bottomMargin: 16
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: Math.min(parent.width - 32, errorText.implicitWidth + 28)
                            height: errorText.implicitHeight + 16
                            radius: 8
                            color: "#d923252a"
                            border.width: 1
                            border.color: "#ffb09b"

                            Text {
                                id: errorText
                                anchors.centerIn: parent
                                width: Math.min(implicitWidth, canvasArea.width - 60)
                                text: developController.errorMessage
                                color: "#ffb09b"
                                font.pixelSize: 12
                                wrapMode: Text.WordWrap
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

                    // 5 px draggable right splitter
                    Item {
                        visible: root.showInspectorDock && !root.compactLayout
                        Layout.preferredWidth: 5
                        Layout.fillHeight: true

                        Rectangle {
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 1
                            height: parent.height
                            color: "#444449"
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.SizeHorCursor
                            property real startX: 0
                            property real startWidth: 304
                            onPressed: function(mouse) {
                                startX = mapToItem(root.contentItem, mouse.x, 0).x
                                startWidth = root.inspectorWidth
                            }
                            onPositionChanged: function(mouse) {
                                if (pressed) {
                                    const curX = mapToItem(root.contentItem, mouse.x, 0).x
                                    root.inspectorWidth = Math.max(280, Math.min(360, startWidth - (curX - startX)))
                                }
                            }
                        }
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

    ExportDialog {
        id: exportDialog
        anchors.centerIn: Overlay.overlay
        controller: developController
        onClosed: keyScope.forceActiveFocus()
    }

    PresetSaveDialog {
        id: presetSaveDialog
        anchors.centerIn: Overlay.overlay
        controller: developController
        onClosed: keyScope.forceActiveFocus()
    }

    CopyPasteScopeDialog {
        id: copyPasteScopeDialog
        anchors.centerIn: Overlay.overlay
        controller: developController
        onClosed: keyScope.forceActiveFocus()
    }

    BatchExportDialog {
        id: batchExportDialog
        anchors.centerIn: Overlay.overlay
        controller: developController
        onManageAiModelRequested: aiModelDialog.open()
        onClosed: keyScope.forceActiveFocus()
    }

    AboutPopup {
        id: aboutPopup
        anchors.centerIn: Overlay.overlay
        controller: developController
        onClosed: keyScope.forceActiveFocus()
    }
}
