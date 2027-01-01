import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "inspectorDock"

    required property var controller
    property string activeGroup: "light"
    property bool editingModeActive: true
    readonly property bool processingPopupOpen: processingPopup.opened
    readonly property bool lensPickerOpen: geometryPanel.lensPickerOpen
    readonly property bool takeoverLocked: controller && controller.agent && controller.agent.takeoverLocked

    signal popupClosed()
    signal savePresetRequested()
    signal manageAiModelRequested()

    function syncLocalToolForActiveGroup() {
        if (!controller || !controller.localTools) return
        if (editingModeActive && takeoverLocked && activeGroup === "masks" && controller.localTools.object.open) return
        if (!editingModeActive || takeoverLocked) {
            if (controller.localTools.activeTool !== 0) {
                controller.localTools.deactivateTools()
            }
            return
        }
        if (activeGroup === "masks" && controller.hasPhoto) {
            controller.localTools.setActiveTool(1)
        } else if (activeGroup === "heal" && controller.hasPhoto) {
            controller.localTools.setActiveTool(2)
        } else if (controller.localTools.activeTool !== 0) {
            controller.localTools.deactivateTools()
        }
    }

    onEditingModeActiveChanged: syncLocalToolForActiveGroup()
    onTakeoverLockedChanged: {
        if (takeoverLocked && processingPopup.opened) processingPopup.close()
        syncLocalToolForActiveGroup()
    }

    onActiveGroupChanged: {
        if (activeGroup !== "geometry" && controller && controller.cropToolActive) {
            controller.setCropToolActive(false)
        }
        syncLocalToolForActiveGroup()
    }

    // 对话框开着时，识别出的主体和物体先等着，免得在对话框背后改了照片。
    Binding {
        target: root.controller.localTools.subject
        property: "dialogOpen"
        value: root.Window.window !== null && root.Window.window.modalOpen === true
    }
    Binding {
        target: root.controller.localTools.object
        property: "dialogOpen"
        value: root.Window.window !== null && root.Window.window.modalOpen === true
    }
    Binding {
        target: root.controller.localTools.subject
        property: "panelOpen"
        value: root.editingModeActive && root.activeGroup === "masks"
    }

    Connections {
        target: root.controller
        function onPhotoStateChanged() {
            if (root.editingModeActive && root.controller && root.controller.hasPhoto &&
                (root.activeGroup === "masks" || root.activeGroup === "heal")) {
                root.syncLocalToolForActiveGroup()
            }
        }
    }

    function openProcessingPopup() {
        processingPopup.open()
    }

    color: "#272729"
    clip: true

    readonly property var groups: [
        { id: "looks", labelKey: "外观" },
        { id: "light", labelKey: "光线" },
        { id: "color", labelKey: "颜色" },
        { id: "detail", labelKey: "细节" },
        { id: "effects", labelKey: "效果" },
        { id: "geometry", labelKey: "几何" },
        { id: "masks", labelKey: "蒙版" },
        { id: "heal", labelKey: "修复" }
    ]

    function isGroupModified(groupId) {
        if (groupId === "looks") return root.controller.looksGroupModified
        if (groupId === "light") return root.controller.lightGroupModified
        if (groupId === "color") return root.controller.colorGroupModified
        if (groupId === "detail") return root.controller.detailGroupModified
        if (groupId === "effects") return root.controller.effectsGroupModified
        if (groupId === "geometry") return root.controller.geometryGroupModified
        if (groupId === "masks") return root.controller.localMasksModified
        if (groupId === "heal") return root.controller.spotHealModified
        return false
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Inspector header
        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 34
            Layout.leftMargin: 10
            Layout.rightMargin: 6
            spacing: 4

            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("调整栏")
                color: "#eeeef2"
                font.pixelSize: 12
                font.weight: Font.DemiBold
                verticalAlignment: Text.AlignVCenter
            }

            ToolbarIconButton {
                objectName: "resetAdjustmentsButton"
                implicitWidth: 28
                implicitHeight: 28
                iconKind: "Reset"
                iconSize: 16
                enabled: root.controller.hasPhoto && root.controller.hasModifiedAdjustments && !root.takeoverLocked
                tooltipText: root.controller.trKey("重置调整")
                onClicked: root.controller.resetAdjustments()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: "#444449"
        }

        // Collapsible 68 px 256-bin RGB Histogram (lutools sony2fuji_analyze_image)
        ColumnLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 10
            Layout.rightMargin: 10
            Layout.topMargin: 6
            Layout.bottomMargin: 6
            spacing: 4

            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                Button {
                    objectName: "shadowClipToggle"
                    readonly property bool active: root.controller.loupe && root.controller.loupe.clippingWarningsEnabled
                    implicitWidth: 20
                    implicitHeight: 20
                    padding: 0
                    hoverEnabled: true
                    focusPolicy: Qt.NoFocus
                    enabled: root.controller.hasPhoto
                    onClicked: if (root.controller.loupe) root.controller.loupe.toggleClippingWarnings()
                    contentItem: Text {
                        anchors.centerIn: parent
                        text: "▲"
                        font.pixelSize: 9
                        color: root.controller.shadowClipped ? "#4ea8ff" : (parent.active ? "#8fc4ff" : "#6c6c76")
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 3
                        color: parent.active ? "#2a4ea8ff" : (parent.hovered ? "#3a3c43" : "transparent")
                        border.width: parent.active ? 1 : 0
                        border.color: "#4ea8ff"
                    }
                    ToolTip.visible: hovered
                    ToolTip.delay: 400
                    ToolTip.text: root.controller.trKey("阴影溢出") + " (" +
                                  (root.controller.loupe ? root.controller.loupe.shadowClipPctText : "0.0%") + ") · J"
                }

                Button {
                    objectName: "histogramToggleButton"
                    Layout.fillWidth: true
                    implicitHeight: 20
                    padding: 0
                    focusPolicy: Qt.NoFocus
                    onClicked: root.controller.setHistogramCollapsed(!root.controller.histogramCollapsed)

                    contentItem: RowLayout {
                        spacing: 5
                        EditorIcon {
                            Layout.preferredWidth: 13
                            Layout.preferredHeight: 13
                            kind: "Histogram"
                            color: "#b1b1bc"
                        }
                        Text {
                            Layout.fillWidth: true
                            text: root.controller.trKey("RGB 直方图")
                            color: "#b1b1bc"
                            font.pixelSize: 11
                            font.weight: Font.Medium
                            verticalAlignment: Text.AlignVCenter
                        }
                        EditorIcon {
                            Layout.preferredWidth: 11
                            Layout.preferredHeight: 11
                            kind: "ChevronDown"
                            rotation: root.controller.histogramCollapsed ? -90 : 0
                            color: "#b1b1bc"
                        }
                    }
                    background: Rectangle { color: "transparent" }
                }

                Button {
                    objectName: "highlightClipToggle"
                    readonly property bool active: root.controller.loupe && root.controller.loupe.clippingWarningsEnabled
                    implicitWidth: 20
                    implicitHeight: 20
                    padding: 0
                    hoverEnabled: true
                    focusPolicy: Qt.NoFocus
                    enabled: root.controller.hasPhoto
                    onClicked: if (root.controller.loupe) root.controller.loupe.toggleClippingWarnings()
                    contentItem: Text {
                        anchors.centerIn: parent
                        text: "▲"
                        font.pixelSize: 9
                        color: root.controller.highlightClipped ? "#ff5c5c" : (parent.active ? "#ff9898" : "#6c6c76")
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 3
                        color: parent.active ? "#2aff5c5c" : (parent.hovered ? "#3a3c43" : "transparent")
                        border.width: parent.active ? 1 : 0
                        border.color: "#ff5c5c"
                    }
                    ToolTip.visible: hovered
                    ToolTip.delay: 400
                    ToolTip.text: root.controller.trKey("高光溢出") + " (" +
                                  (root.controller.loupe ? root.controller.loupe.highlightClipPctText : "0.0%") + ") · J"
                }
            }

            HistogramItem {
                id: histogramItem
                objectName: "rgbHistogramItem"
                visible: !root.controller.histogramCollapsed
                Layout.fillWidth: true
                Layout.preferredHeight: 68
                Component.onCompleted: root.controller.attachHistogram(histogramItem)
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: "#444449"
        }

        // Live SDR group tabs (Looks / Light / Color)
        Flow {
            Layout.fillWidth: true
            Layout.margins: 8
            spacing: 4

            Repeater {
                model: root.groups

                delegate: Button {
                    id: groupBtn
                    objectName: "inspectorTab_" + modelData.id
                    required property var modelData
                    readonly property bool isActive: root.activeGroup === modelData.id

                    implicitHeight: 27
                    leftPadding: 8
                    rightPadding: 8
                    hoverEnabled: true
                    focusPolicy: Qt.NoFocus
                    onClicked: root.activeGroup = modelData.id

                    contentItem: Row {
                        spacing: 4
                        anchors.centerIn: parent

                        Text {
                            text: root.controller.trKey(modelData.labelKey)
                            color: groupBtn.isActive ? "#f2ce48" : "#eeeef2"
                            font.pixelSize: 12
                            font.weight: groupBtn.isActive ? Font.DemiBold : Font.Medium
                            verticalAlignment: Text.AlignVCenter
                        }

                        Rectangle {
                            visible: root.isGroupModified(modelData.id)
                            width: 4
                            height: 4
                            radius: 2
                            anchors.verticalCenter: parent.verticalCenter
                            color: "#f2ce48"
                        }
                    }

                    background: Rectangle {
                        radius: 4
                        color: groupBtn.isActive
                               ? "#21f2ce48"
                               : (groupBtn.hovered ? "#41454d" : "transparent")
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: "#444449"
        }

        // Non-overlapping takeover lock notice above scrollable adjustment tools
        Rectangle {
            objectName: "inspectorTakeoverLockBanner"
            visible: root.takeoverLocked
            Layout.fillWidth: true
            Layout.leftMargin: 10
            Layout.rightMargin: 10
            Layout.topMargin: 8
            Layout.bottomMargin: 2
            Layout.preferredHeight: lockNoticeText.implicitHeight + 14
            radius: 5
            color: "#e62d2416"
            border.width: 1
            border.color: "#e5a93c"

            Text {
                id: lockNoticeText
                anchors.fill: parent
                anchors.margins: 7
                text: root.controller.trKey("Agent 接管期间调色参数已锁定（直方图与看图对比仍可用）")
                color: "#f7da6e"
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }
        }

        // Scrollable adjustment tools (locked while external Agent owns takeover)
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ScrollView {
                id: inspectorScrollView
                objectName: "inspectorAdjustmentsScroll"
                anchors.fill: parent
                contentWidth: availableWidth // long unwrapped text must not let the panel slide sideways
                enabled: !root.takeoverLocked
                opacity: root.takeoverLocked ? 0.62 : 1.0
                clip: true
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            ColumnLayout {
                width: Math.max(0, root.width - 20)
                x: 10
                y: 10
                spacing: 12

                LooksPanel {
                    id: looksPanel
                    Layout.fillWidth: true
                    visible: root.activeGroup === "looks"
                    panelActive: root.visible && root.editingModeActive && root.activeGroup === "looks"
                    scrollViewport: inspectorScrollView
                    controller: root.controller
                    onSavePresetRequested: root.savePresetRequested()
                    onFocusFinished: root.popupClosed()
                }

                LightPanel {
                    Layout.fillWidth: true
                    visible: root.activeGroup === "light"
                    controller: root.controller
                }

                ColorPanel {
                    Layout.fillWidth: true
                    visible: root.activeGroup === "color"
                    controller: root.controller
                }

                DetailPanel {
                    Layout.fillWidth: true
                    visible: root.activeGroup === "detail"
                    controller: root.controller
                    onManageAiModelRequested: root.manageAiModelRequested()
                }

                EffectsPanel {
                    Layout.fillWidth: true
                    visible: root.activeGroup === "effects"
                    controller: root.controller
                }

                GeometryPanel {
                    id: geometryPanel
                    Layout.fillWidth: true
                    visible: root.activeGroup === "geometry"
                    controller: root.controller
                    onPopupClosed: root.popupClosed()
                }

                LocalMasksPanel {
                    Layout.fillWidth: true
                    visible: root.activeGroup === "masks"
                    controller: root.controller
                    onManageAiModelRequested: root.manageAiModelRequested()
                }

                SpotHealPanel {
                    Layout.fillWidth: true
                    visible: root.activeGroup === "heal"
                    controller: root.controller
                }

                Item {
                    Layout.preferredHeight: 8
                }
            }
            }

            Rectangle {
                objectName: "inspectorTakeoverLockOverlay"
                visible: root.takeoverLocked
                anchors.fill: parent
                color: "#22181a1e"

                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.AllButtons
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: "#444449"
        }

        // Bottom active look + processing settings footer
        Rectangle {
            id: footerBar
            Layout.fillWidth: true
            Layout.preferredHeight: 46
            color: "#252528"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 8
                spacing: 8

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 1

                    Text {
                        text: root.controller.trKey("当前外观")
                        color: "#b1b1bc"
                        font.pixelSize: 10
                    }

                    Text {
                        objectName: "activeLookFooterLabel"
                        Layout.fillWidth: true
                        text: root.controller.activeLookTitle
                        color: root.controller.lookKind !== "neutral" ? "#f2ce48" : "#eeeef2"
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                    }
                }

                Button {
                    id: processingBtn
                    objectName: "processingSettingsButton"
                    enabled: !root.takeoverLocked
                    implicitHeight: 28
                    leftPadding: 8
                    rightPadding: 8
                    hoverEnabled: true
                    focusPolicy: Qt.NoFocus
                    onClicked: processingPopup.opened ? processingPopup.close() : processingPopup.open()

                    contentItem: RowLayout {
                        spacing: 4
                        EditorIcon {
                            Layout.preferredWidth: 14
                            Layout.preferredHeight: 14
                            kind: "Processing"
                            color: processingPopup.opened ? "#f2ce48" : "#b1b1bc"
                        }
                        Text {
                            text: root.controller.processingSummaryText
                            color: processingPopup.opened ? "#f2ce48" : "#eeeef2"
                            font.family: "monospace"
                            font.pixelSize: 11
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                    background: Rectangle {
                        radius: 4
                        color: processingPopup.opened ? "#21f2ce48" : (parent.hovered ? "#3a3c43" : "#212124")
                        border.width: 1
                        border.color: processingPopup.opened ? "#f2ce48" : "#444449"
                    }
                }
            }
        }
    }

    ProcessingPopup {
        id: processingPopup
        controller: root.controller
        width: Math.max(256, root.width - 16)
        x: root.width - width - 8
        y: Math.max(8, footerBar.y - implicitHeight - 6)
        onClosed: root.popupClosed()
        onJumpToDetailRequested: {
            root.activeGroup = "detail"
            processingPopup.close()
        }
    }
}
