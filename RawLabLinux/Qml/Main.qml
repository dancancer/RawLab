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

    property string workspaceMode: "editing"   // editing | selection | preview
    property string lastNonPreviewMode: "editing"
    readonly property bool compactLayout: width < 1180

    property bool libraryDocked: true
    property bool libraryDrawerOpen: false
    property bool inspectorVisible: true
    property bool infoVisible: false
    property real libraryWidth: 232
    property real inspectorWidth: 304

    onCompactLayoutChanged: {
        libraryDrawerOpen = false
    }

    onActiveChanged: {
        if (!active && keyScope.backslashHeld) {
            keyScope.backslashHeld = false
            developController.setComparingBefore(false)
        }
    }

    readonly property bool showDockedLibrary: libraryDocked && workspaceMode !== "preview" && !compactLayout
    readonly property bool showOverlayLibrary: libraryDrawerOpen && workspaceMode !== "preview" && compactLayout
    readonly property bool libraryVisible: compactLayout ? showOverlayLibrary : showDockedLibrary
    readonly property bool showInspectorDock: inspectorVisible && workspaceMode === "editing" && developController.hasPhoto
    readonly property real effectiveInspectorWidth: compactLayout ? 280 : inspectorWidth

    function toggleLibrary() {
        if (workspaceMode === "preview") {
            return
        }
        if (compactLayout) {
            libraryDrawerOpen = !libraryDrawerOpen
        } else {
            libraryDocked = !libraryDocked
        }
    }

    function setWorkspaceMode(mode) {
        if (mode === workspaceMode) {
            return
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
    }

    function zoomByStep(multiplier) {
        if (!developController.hasPhoto) {
            return
        }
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

    FileDialog {
        id: openFileDialog
        title: developController.trKey("打开照片")
        nameFilters: [
            "Photos (*.arw *.dng *.cr3 *.cr2 *.nef *.raf *.orf *.rw2 *.pef *.srw *.x3f *.jpg *.jpeg *.png *.tif *.tiff *.heic *.heif *.avif *.webp)",
            "All Files (*)"
        ]
        onAccepted: developController.openUrl(selectedFile)
    }

    Shortcut {
        sequence: "Ctrl+O"
        enabled: !aboutPopup.opened
        onActivated: openFolderDialog.open()
    }
    Shortcut {
        sequence: "Ctrl+Shift+O"
        enabled: !aboutPopup.opened
        onActivated: openFileDialog.open()
    }
    Shortcut {
        sequence: "Ctrl+Alt+L"
        enabled: !aboutPopup.opened && root.workspaceMode !== "preview"
        onActivated: root.toggleLibrary()
    }
    Shortcut {
        sequence: "Ctrl+Alt+A"
        enabled: !aboutPopup.opened && root.workspaceMode === "editing" && developController.hasPhoto
        onActivated: root.inspectorVisible = !root.inspectorVisible
    }
    Shortcut {
        sequence: "Ctrl+0"
        enabled: !aboutPopup.opened
        onActivated: {
            if (!developController.fitMode) {
                developController.toggleFitActual()
            }
        }
    }
    Shortcut {
        sequence: "Ctrl+1"
        enabled: !aboutPopup.opened
        onActivated: {
            if (developController.hasPhoto) {
                developController.setActualSize()
            }
        }
    }
    Shortcut {
        sequence: "Z"
        enabled: !aboutPopup.opened
        onActivated: {
            if (developController.hasPhoto) {
                developController.toggleFitActual()
            }
        }
    }
    Shortcut {
        sequence: "Ctrl++"
        enabled: !aboutPopup.opened
        onActivated: root.zoomByStep(1.25)
    }
    Shortcut {
        sequence: "Ctrl+="
        enabled: !aboutPopup.opened
        onActivated: root.zoomByStep(1.25)
    }
    Shortcut {
        sequence: "Ctrl+-"
        enabled: !aboutPopup.opened
        onActivated: root.zoomByStep(0.8)
    }
    Shortcut {
        sequence: "I"
        enabled: !aboutPopup.opened
        onActivated: {
            if (developController.hasPhoto) {
                root.infoVisible = !root.infoVisible
            }
        }
    }
    Shortcut {
        sequence: "Ctrl+Q"
        onActivated: Qt.quit()
    }

    Item {
        id: keyScope
        anchors.fill: parent
        focus: true
        property bool backslashHeld: false

        onActiveFocusChanged: {
            if (!activeFocus && backslashHeld) {
                backslashHeld = false
                developController.setComparingBefore(false)
            }
        }

        Keys.onPressed: function(event) {
            if (aboutPopup.opened) {
                return
            }
            if (event.key === Qt.Key_Backslash && !event.isAutoRepeat) {
                backslashHeld = true
                developController.setComparingBefore(true)
                event.accepted = true
            } else if (event.key === Qt.Key_Escape) {
                if (root.showOverlayLibrary) {
                    root.libraryDrawerOpen = false
                    event.accepted = true
                } else if (root.workspaceMode === "preview") {
                    root.setWorkspaceMode(root.lastNonPreviewMode)
                    event.accepted = true
                }
            }
        }
        Keys.onReleased: function(event) {
            if (event.key === Qt.Key_Backslash && !event.isAutoRepeat && backslashHeld) {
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
                libraryVisible: root.libraryVisible
                inspectorVisible: root.showInspectorDock
                infoVisible: root.infoVisible
                onOpenFolderRequested: openFolderDialog.open()
                onOpenFileRequested: openFileDialog.open()
                onQuitRequested: Qt.quit()
                onToggleLibraryRequested: root.toggleLibrary()
                onToggleInspectorRequested: {
                    if (root.workspaceMode === "editing" && developController.hasPhoto) {
                        root.inspectorVisible = !root.inspectorVisible
                    }
                }
                onToggleInfoRequested: root.infoVisible = !root.infoVisible
                onFitRequested: {
                    if (!developController.fitMode) {
                        developController.toggleFitActual()
                    }
                }
                onActualSizeRequested: developController.setActualSize()
                onZoomInRequested: root.zoomByStep(1.25)
                onZoomOutRequested: root.zoomByStep(0.8)
                onToggleMarginRequested: developController.setCanvasMargin(developController.canvasMargin > 0 ? 0 : 16)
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
                onFitRequested: {
                    if (!developController.fitMode) {
                        developController.toggleFitActual()
                    }
                }
                onActualSizeRequested: developController.setActualSize()
                onZoomInRequested: root.zoomByStep(1.25)
                onZoomOutRequested: root.zoomByStep(0.8)
                onToggleMarginRequested: developController.setCanvasMargin(developController.canvasMargin > 0 ? 0 : 16)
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
                            visible: developController.hasPhoto && root.workspaceMode !== "selection"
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
                            enabled: developController.hasPhoto && root.workspaceMode !== "selection"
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

                        // Select mode contact sheet
                        Item {
                            anchors.fill: parent
                            visible: root.workspaceMode === "selection" && developController.folderPhotoNames.length > 0

                            GridView {
                                id: contactSheet
                                anchors.fill: parent
                                anchors.margins: 14
                                clip: true
                                model: developController.folderPhotoNames
                                cellWidth: 176
                                cellHeight: 152

                                delegate: Item {
                                    required property int index
                                    required property string modelData
                                    width: contactSheet.cellWidth
                                    height: contactSheet.cellHeight
                                    readonly property bool isCurrent: index === developController.currentFolderIndex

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
                                            onClicked: developController.openFolderPhoto(index)
                                            onDoubleClicked: {
                                                developController.openFolderPhoto(index)
                                                root.setWorkspaceMode("editing")
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        // Empty Selection Mode Notice (when folder has 0 photos or single-file portal restricted)
                        Column {
                            objectName: "selectionEmptyNotice"
                            anchors.centerIn: parent
                            visible: root.workspaceMode === "selection" && developController.folderPhotoNames.length === 0
                            spacing: 10

                            Text {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: developController.trKey("无照片")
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
                                text: developController.trKey("打开文件夹")
                                onClicked: openFolderDialog.open()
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

                        // Empty Welcome View
                        WelcomeView {
                            anchors.fill: parent
                            visible: root.workspaceMode !== "selection" && !developController.hasPhoto && developController.errorMessage.length === 0
                            controller: developController
                            onOpenFolderRequested: openFolderDialog.open()
                            onOpenFileRequested: openFileDialog.open()
                        }

                        // Floating Photo Info Overlay (I)
                        Rectangle {
                            objectName: "photoInfoOverlay"
                            visible: root.infoVisible && developController.hasPhoto && root.workspaceMode !== "selection"
                            anchors.top: parent.top
                            anchors.left: parent.left
                            anchors.margins: 14
                            width: Math.min(360, parent.width - 28)
                            height: infoCol.implicitHeight + 20
                            radius: 5
                            color: "#d923252a"
                            border.width: 1
                            border.color: "#444449"

                            Column {
                                id: infoCol
                                anchors.fill: parent
                                anchors.margins: 10
                                spacing: 4

                                Text {
                                    width: parent.width
                                    text: developController.fileName
                                    color: "#eeeef2"
                                    font.pixelSize: 13
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideMiddle
                                }
                                Text {
                                    width: parent.width
                                    text: developController.currentPath
                                    color: "#b1b1bc"
                                    font.family: "monospace"
                                    font.pixelSize: 10
                                    elide: Text.ElideMiddle
                                }
                                Text {
                                    text: (developController.imageWidth > 0 && developController.imageHeight > 0)
                                          ? (developController.imageWidth + " × " + developController.imageHeight + " · " + developController.backendName)
                                          : developController.backendName
                                    color: "#eeeef2"
                                    font.family: "monospace"
                                    font.pixelSize: 11
                                }
                            }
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
                        visible: root.showInspectorDock
                        Layout.preferredWidth: root.effectiveInspectorWidth
                        Layout.fillHeight: true
                        controller: developController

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
            }
        }
    }

    Popup {
        id: aboutPopup
        anchors.centerIn: Overlay.overlay
        width: 360
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        padding: 18
        onClosed: keyScope.forceActiveFocus()
        background: Rectangle {
            color: "#292c32"
            border.width: 1
            border.color: "#444449"
            radius: 6
        }
        contentItem: ColumnLayout {
            spacing: 8
            Text {
                text: developController.trKey("关于 RawLab")
                color: "#eeeef2"
                font.pixelSize: 15
                font.weight: Font.DemiBold
            }
            Text {
                text: "RawLab Linux " + developController.appVersion
                color: "#f2ce48"
                font.family: "monospace"
                font.pixelSize: 12
            }
            Text {
                Layout.fillWidth: true
                text: "Qt 6.8 Quick (LGPL-3.0-only) · libsony2fuji C ABI"
                color: "#b1b1bc"
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }
            Button {
                Layout.alignment: Qt.AlignRight
                focusPolicy: Qt.NoFocus
                text: developController.trKey("关闭")
                onClicked: aboutPopup.close()
            }
        }
    }
}
