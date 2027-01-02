import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "inspectorDock"

    required property var controller
    // 兼容外部调用方（快捷键、CLI、测试）继续读写 "masks" 和 "heal"；"local" 表示展开局部组但两个子分区都收起。
    property string activeGroup: "light"
    property string lastLocalSubGroup: "masks"
    property bool editingModeActive: true
    readonly property bool isLocalGroup: activeGroup === "local" || activeGroup === "masks" || activeGroup === "heal"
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
    onVisibleChanged: if (!visible && controller && controller.localTools) controller.localTools.exitMaskLayerIsolation()
    onTakeoverLockedChanged: {
        if (takeoverLocked) {
            ParameterInputGuard.cancelAll()
            if (processingPopup.opened) processingPopup.close()
        }
        syncLocalToolForActiveGroup()
    }

    onActiveGroupChanged: {
        ParameterInputGuard.cancelAll()
        if (activeGroup === "masks" || activeGroup === "heal") {
            lastLocalSubGroup = activeGroup
        }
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

    color: Theme.dockSurface
    clip: true

    // 按 Mac 分组与顺序排列：外观、光线、颜色、效果、细节、局部、几何与镜头。
    readonly property var groups: [
        { id: "looks", labelKey: "外观" },
        { id: "light", labelKey: "光线" },
        { id: "color", labelKey: "颜色" },
        { id: "effects", labelKey: "效果" },
        { id: "detail", labelKey: "细节" },
        { id: "local", labelKey: "局部" },
        { id: "geometry", labelKey: "几何与镜头" }
    ]

    function isTabActive(tabId) {
        if (tabId === "local") return root.isLocalGroup
        return root.activeGroup === tabId
    }

    function isGroupModified(groupId) {
        if (groupId === "looks") return root.controller.looksGroupModified
        if (groupId === "light") return root.controller.lightGroupModified
        if (groupId === "color") return root.controller.colorGroupModified
        if (groupId === "detail") return root.controller.detailGroupModified
        if (groupId === "effects") return root.controller.effectsGroupModified
        if (groupId === "geometry") return root.controller.geometryGroupModified
        if (groupId === "local") return root.controller.localMasksModified || root.controller.spotHealModified
        if (groupId === "masks") return root.controller.localMasksModified
        if (groupId === "heal") return root.controller.spotHealModified
        return false
    }

    function selectGroupTab(tabId) {
        if (tabId === "local") {
            if (!root.isLocalGroup) {
                root.activeGroup = (root.lastLocalSubGroup === "heal") ? "heal" : "masks"
            }
            return
        }
        root.activeGroup = tabId
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Inspector header
        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 34
            Layout.leftMargin: Theme.panelPadding
            Layout.rightMargin: 6
            spacing: 4

            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("调整栏")
                color: Theme.foreground
                font.pixelSize: Theme.bodySize
                font.weight: Font.DemiBold
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
            }

            // 外层始终启用以接收悬停事件，确保按钮变灰时仍能显示禁用原因提示。
            Item {
                id: autoAdjustSlot
                objectName: "autoAdjustButtonSlot"
                implicitWidth: 28
                implicitHeight: 28

                HoverHandler { id: autoAdjustHover }

                ToolbarIconButton {
                    id: autoAdjustButton
                    objectName: "autoAdjustButton"
                    anchors.fill: parent
                    implicitWidth: 28
                    implicitHeight: 28
                    iconKind: "Auto"
                    iconSize: 16
                    busy: root.controller.autoAdjust.running
                    enabled: root.controller.autoAdjust.canRun
                    tooltipText: ""
                    Accessible.role: Accessible.Button
                    Accessible.name: root.controller.autoAdjust.accessibleName
                    Accessible.description: root.controller.autoAdjust.accessibleDescription
                    onClicked: root.controller.autoAdjust.trigger()
                }

                ToolTip.visible: autoAdjustHover.hovered && root.controller.autoAdjust.tooltipText.length > 0
                ToolTip.delay: 450
                ToolTip.text: root.controller.autoAdjust.tooltipText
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
            color: Theme.divider
        }

        // Collapsible 68 px 256-bin RGB Histogram (Mac-style header + clipping % footer; HistogramItem painting untouched)
        ColumnLayout {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.panelPadding
            Layout.rightMargin: Theme.panelPadding
            Layout.topMargin: 6
            Layout.bottomMargin: 6
            spacing: 4

            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                Button {
                    objectName: "histogramToggleButton"
                    Layout.fillWidth: true
                    implicitHeight: 24
                    padding: 0
                    hoverEnabled: true
                    focusPolicy: Qt.NoFocus
                    onClicked: root.controller.setHistogramCollapsed(!root.controller.histogramCollapsed)

                    Accessible.role: Accessible.Button
                    Accessible.name: root.controller.trKey("直方图")
                    Accessible.checkable: true
                    Accessible.checked: !root.controller.histogramCollapsed

                    contentItem: RowLayout {
                        spacing: 6
                        EditorIcon {
                            Layout.preferredWidth: 10
                            Layout.preferredHeight: 10
                            kind: "ChevronDown"
                            rotation: root.controller.histogramCollapsed ? -90 : 0
                            color: Theme.muted
                        }
                        Text {
                            Layout.fillWidth: true
                            text: root.controller.trKey("直方图")
                            color: Theme.foreground
                            font.pixelSize: Theme.bodySize
                            font.weight: Font.DemiBold
                            verticalAlignment: Text.AlignVCenter
                            elide: Text.ElideRight
                        }
                    }
                    background: Rectangle {
                        radius: Theme.radiusSmall
                        color: parent.hovered ? Theme.hoverSurface : "transparent"
                    }
                }

                Button {
                    objectName: "clippingWarningToggle"
                    readonly property bool active: root.controller.loupe && root.controller.loupe.clippingWarningsEnabled
                    readonly property bool anyClipped: root.controller.highlightClipped || root.controller.shadowClipped
                    implicitWidth: 24
                    implicitHeight: 24
                    padding: 0
                    hoverEnabled: true
                    focusPolicy: Qt.NoFocus
                    enabled: root.controller.hasPhoto
                    onClicked: if (root.controller.loupe) root.controller.loupe.toggleClippingWarnings()

                    Accessible.role: Accessible.CheckBox
                    Accessible.name: root.controller.trKey("溢出警告")
                    Accessible.checkable: true
                    Accessible.checked: active

                    contentItem: Item {
                        EditorIcon {
                            anchors.centerIn: parent
                            width: 14
                            height: 14
                            kind: "Clipping"
                            color: parent.parent.active
                                   ? Theme.accent
                                   : (parent.parent.anyClipped ? Theme.danger : Theme.muted)
                        }
                    }
                    background: Rectangle {
                        radius: Theme.radiusSmall
                        color: parent.active
                               ? Theme.selectedSurface
                               : (parent.hovered ? Theme.hoverSurface : "transparent")
                    }
                    ToolTip.visible: hovered
                    ToolTip.delay: 400
                    ToolTip.text: root.controller.trKey("溢出警告") + " (J) · " +
                                  root.controller.trKey("高光 {0}").replace("{0}", root.controller.loupe ? root.controller.loupe.highlightClipPctText : "0.0%") + " / " +
                                  root.controller.trKey("黑位 {0}").replace("{0}", root.controller.loupe ? root.controller.loupe.shadowClipPctText : "0.0%")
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

            RowLayout {
                objectName: "histogramClippingSummary"
                visible: !root.controller.histogramCollapsed
                Layout.fillWidth: true
                spacing: 12

                Text {
                    text: root.controller.trKey("高光 {0}").replace(
                        "{0}",
                        root.controller.loupe ? root.controller.loupe.highlightClipPctText : "0.0%"
                    )
                    color: root.controller.highlightClipped ? "#ff6b6b" : Theme.muted
                    font.pixelSize: Theme.captionSize
                    elide: Text.ElideRight
                }

                Text {
                    text: root.controller.trKey("黑位 {0}").replace(
                        "{0}",
                        root.controller.loupe ? root.controller.loupe.shadowClipPctText : "0.0%"
                    )
                    color: root.controller.shadowClipped ? "#6cb4ff" : Theme.muted
                    font.pixelSize: Theme.captionSize
                    elide: Text.ElideRight
                }

                Item { Layout.fillWidth: true }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.divider
        }

        // 7 Mac-ordered group tabs
        Flow {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.panelPadding
            Layout.rightMargin: Theme.panelPadding
            Layout.topMargin: 6
            Layout.bottomMargin: 6
            spacing: 4

            Repeater {
                model: root.groups

                delegate: Button {
                    id: groupBtn
                    objectName: "inspectorTab_" + modelData.id
                    required property var modelData
                    readonly property bool isActive: root.isTabActive(modelData.id)

                    implicitHeight: 28
                    leftPadding: 7
                    rightPadding: 7
                    hoverEnabled: true
                    focusPolicy: Qt.NoFocus
                    onClicked: root.selectGroupTab(modelData.id)

                    Accessible.role: Accessible.Button
                    Accessible.name: root.controller.trKey(modelData.labelKey)
                    Accessible.checked: groupBtn.isActive

                    contentItem: Row {
                        spacing: 4
                        anchors.centerIn: parent

                        Text {
                            text: root.controller.trKey(modelData.labelKey)
                            color: groupBtn.isActive ? Theme.accent : Theme.foreground
                            font.pixelSize: Theme.bodySize
                            font.weight: groupBtn.isActive ? Font.DemiBold : Font.Normal
                            verticalAlignment: Text.AlignVCenter
                        }

                        Rectangle {
                            visible: root.isGroupModified(modelData.id)
                            width: 4
                            height: 4
                            radius: 2
                            anchors.verticalCenter: parent.verticalCenter
                            color: Theme.accent
                        }
                    }

                    background: Rectangle {
                        radius: Theme.radiusControl
                        color: groupBtn.down
                               ? Theme.pressedSurface
                               : (groupBtn.isActive
                                  ? Theme.selectedSurface
                                  : (groupBtn.hovered ? Theme.hoverSurface : "transparent"))
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.divider
        }

        // Non-overlapping takeover lock notice above scrollable adjustment tools
        Rectangle {
            objectName: "inspectorTakeoverLockBanner"
            visible: root.takeoverLocked
            Layout.fillWidth: true
            Layout.leftMargin: Theme.panelPadding
            Layout.rightMargin: Theme.panelPadding
            Layout.topMargin: 8
            Layout.bottomMargin: 2
            Layout.preferredHeight: lockNoticeText.implicitHeight + 14
            radius: Theme.radiusControl
            color: "#e62d2416"
            border.width: 1
            border.color: "#e5a93c"

            Text {
                id: lockNoticeText
                anchors.fill: parent
                anchors.margins: 7
                text: root.controller.trKey("Agent 接管期间调色参数已锁定（直方图与看图对比仍可用）")
                color: Theme.accentHover
                font.pixelSize: Theme.captionSize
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
                width: Math.max(0, root.width - Theme.panelPadding * 2)
                x: Theme.panelPadding
                y: 8
                spacing: 0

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

                EffectsPanel {
                    Layout.fillWidth: true
                    visible: root.activeGroup === "effects"
                    controller: root.controller
                }

                DetailPanel {
                    Layout.fillWidth: true
                    visible: root.activeGroup === "detail"
                    controller: root.controller
                    onManageAiModelRequested: root.manageAiModelRequested()
                }

                // 局部组：局部蒙版与污点修复两个互斥可折叠分区，展开哪个就启用对应工具。
                ColumnLayout {
                    id: localGroupPanel
                    objectName: "localGroupPanel"
                    Layout.fillWidth: true
                    visible: root.isLocalGroup
                    spacing: 0

                    CollapsibleSection {
                        id: localMasksSection
                        Layout.fillWidth: true
                        showTopDivider: false
                        headerObjectName: "localMasksSectionHeader"
                        title: root.controller.trKey("局部蒙版")
                        modified: root.controller.localMasksModified
                        expanded: root.activeGroup === "masks"
                        onToggled: function(nextExpanded) {
                            root.activeGroup = nextExpanded ? "masks" : "local"
                        }

                        LocalMasksPanel {
                            Layout.fillWidth: true
                            controller: root.controller
                            onManageAiModelRequested: root.manageAiModelRequested()
                        }
                    }

                    CollapsibleSection {
                        id: spotHealSection
                        Layout.fillWidth: true
                        showTopDivider: true
                        headerObjectName: "spotHealSectionHeader"
                        title: root.controller.trKey("污点修复")
                        modified: root.controller.spotHealModified
                        expanded: root.activeGroup === "heal"
                        onToggled: function(nextExpanded) {
                            root.activeGroup = nextExpanded ? "heal" : "local"
                        }

                        SpotHealPanel {
                            Layout.fillWidth: true
                            controller: root.controller
                        }
                    }
                }

                GeometryPanel {
                    id: geometryPanel
                    Layout.fillWidth: true
                    visible: root.activeGroup === "geometry"
                    controller: root.controller
                    onPopupClosed: root.popupClosed()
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
            color: Theme.divider
        }

        // Bottom active look + icon-only processing settings button (version in tooltip)
        Rectangle {
            id: footerBar
            Layout.fillWidth: true
            Layout.preferredHeight: 48
            color: Theme.dockSurface

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.panelPadding
                anchors.rightMargin: 8
                spacing: 8

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 1

                    Text {
                        text: root.controller.trKey("当前外观")
                        color: Theme.muted
                        font.pixelSize: Theme.captionSize
                    }

                    Text {
                        objectName: "activeLookFooterLabel"
                        Layout.fillWidth: true
                        text: root.controller.activeLookTitle
                        color: root.controller.lookKind !== "neutral" ? Theme.accent : Theme.foreground
                        font.pixelSize: Theme.bodySize
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                    }
                }

                ToolbarIconButton {
                    id: processingBtn
                    objectName: "processingSettingsButton"
                    enabled: !root.takeoverLocked
                    implicitWidth: 30
                    implicitHeight: 30
                    iconKind: "Processing"
                    iconSize: 16
                    active: processingPopup.opened
                    tooltipText: root.controller.trKey("照片处理") + " · " + root.controller.processingSummaryText
                    Accessible.name: root.controller.trKey("照片处理") + " " + root.controller.processingSummaryText
                    onClicked: processingPopup.opened ? processingPopup.close() : processingPopup.open()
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
