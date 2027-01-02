import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 无外框色调曲线编辑区（承载在 LightPanel 的“曲线”分区内，对齐 Mac ToneCurveControls）。
ColumnLayout {
    id: root
    objectName: "toneCurveCard"

    required property var controller
    readonly property var cu: controller ? controller.curveUi : null
    readonly property bool interactiveReady: controller && controller.hasPhoto &&
                                             !(controller.agent && controller.agent.takeoverLocked)

    Layout.fillWidth: true
    Layout.maximumWidth: 340
    spacing: 8

    readonly property var tabMeta: [
        { tab: 0, key: "parametric" },
        { tab: 1, key: "rgb" },
        { tab: 2, key: "red" },
        { tab: 3, key: "green" },
        { tab: 4, key: "blue" }
    ]

    function presetTitle(code) {
        if (!root.controller) return ""
        if (code === 1) return root.controller.trKey("中对比度")
        if (code === 2) return root.controller.trKey("强对比度")
        if (code === 3) return root.controller.trKey("自定义")
        return root.controller.trKey("线性")
    }

    ToneCurveContextMenu {
        id: contextMenu
        controller: root.controller
        curveTarget: root.cu
        showResetAll: true
    }

    // 1. 顶栏单行矢量图标（左侧固定 28 宽空白与右侧重置对称，中间五图标严格居中）
    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Item {
            implicitWidth: 28
            implicitHeight: 26
            Layout.preferredWidth: 28
            Layout.minimumWidth: 28
            Layout.maximumWidth: 28
            Layout.alignment: Qt.AlignVCenter
        }

        Item {
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            Layout.minimumWidth: 0
        }

        Row {
            objectName: "curveHeaderIconsRow"
            spacing: 5
            Layout.alignment: Qt.AlignVCenter

            Repeater {
                model: root.tabMeta
                delegate: AbstractButton {
                    id: tabBtn
                    required property var modelData
                    objectName: "curveTabButton_" + modelData.key
                    implicitWidth: 26
                    implicitHeight: 26
                    hoverEnabled: true
                    activeFocusOnTab: true

                    readonly property bool isSelected: root.cu !== null && root.cu.activeTab === modelData.tab
                    readonly property bool isModified: {
                        const _ = root.cu ? root.cu.anyCurveModified : false
                        const __ = root.cu ? root.cu.activeTabModified : false
                        return root.cu !== null && root.cu.isTabModified(modelData.tab)
                    }
                    readonly property string titleText: root.cu ? root.cu.tabTitle(modelData.tab) : ""
                    readonly property string statusText: {
                        const _ = isModified
                        return root.cu ? root.cu.tabAccessibleStatus(modelData.tab) : ""
                    }

                    onClicked: if (root.cu) root.cu.selectTab(modelData.tab)

                    ToolTip.visible: hovered && titleText.length > 0
                    ToolTip.delay: 400
                    ToolTip.text: titleText

                    Accessible.role: Accessible.Button
                    Accessible.name: titleText
                    Accessible.description: statusText
                    Accessible.checkable: true
                    Accessible.checked: isSelected

                    background: Rectangle {
                        radius: 13
                        antialiasing: true
                        color: tabBtn.isSelected
                               ? "#26f2ce48"
                               : (tabBtn.hovered ? Theme.hoverSurface : "#0affffff")
                        border.width: tabBtn.isSelected ? 1.5 : 1.0
                        border.color: tabBtn.isSelected
                                      ? Theme.accent
                                      : (tabBtn.activeFocus ? "#a6f2ce48" : "#1affffff")
                    }

                    contentItem: Item {
                        ToneCurveHeaderIcon {
                            anchors.centerIn: parent
                            kind: tabBtn.modelData.tab
                            selected: tabBtn.isSelected
                        }

                        Rectangle {
                            objectName: tabBtn.objectName + "_modifiedDot"
                            visible: tabBtn.isModified
                            width: 5
                            height: 5
                            radius: 2.5
                            antialiasing: true
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.rightMargin: -0.5
                            anchors.topMargin: -0.5
                            color: Theme.accent
                            border.width: 0.8
                            border.color: "#d9000000"
                        }
                    }
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            Layout.minimumWidth: 0
        }

        Item {
            id: resetSlot
            implicitWidth: 28
            implicitHeight: 26
            Layout.preferredWidth: 28
            Layout.minimumWidth: 28
            Layout.maximumWidth: 28
            Layout.alignment: Qt.AlignVCenter

            readonly property bool canResetCurrent: root.interactiveReady && root.cu !== null && root.cu.activeTabModified
            readonly property bool canResetAny: root.interactiveReady && root.cu !== null && root.cu.anyCurveModified

            AbstractButton {
                id: resetBtn
                objectName: "curveResetButton"
                anchors.fill: parent
                enabled: resetSlot.canResetCurrent
                hoverEnabled: true
                activeFocusOnTab: true
                onClicked: if (root.cu) root.cu.resetActiveTab()

                Keys.onMenuPressed: function(event) {
                    if (root.cu) {
                        root.cu.cancelActiveDrag()
                        ParameterInputGuard.commitAll()
                        contextMenu.openResetHeaderMenu(resetSlot, 0, resetSlot.height + 2)
                    }
                    event.accepted = true
                }

                Accessible.role: Accessible.Button
                Accessible.name: root.controller ? root.controller.trKey("重置这条曲线") : ""

                background: Rectangle {
                    radius: 13
                    color: resetBtn.enabled && resetBtn.down
                           ? Theme.pressedSurface
                           : ((resetBtn.enabled && resetBtn.hovered) || rightResetArea.containsMouse
                              ? Theme.hoverSurface
                              : "transparent")
                    border.width: resetBtn.activeFocus ? 1 : 0
                    border.color: "#a6f2ce48"
                }

                contentItem: Item {
                    EditorIcon {
                        anchors.centerIn: parent
                        width: 14
                        height: 14
                        kind: "Reset"
                        color: resetBtn.enabled ? Theme.foreground : "#73848490"
                    }
                }
            }

            // 当前曲线未改但其他通道改过时，右键重置按钮仍可弹出菜单选择“重置全部曲线”。
            MouseArea {
                id: rightResetArea
                anchors.fill: parent
                acceptedButtons: Qt.RightButton
                hoverEnabled: true
                onPressed: function(mouse) {
                    if (mouse.button === Qt.RightButton && root.cu) {
                        root.cu.cancelActiveDrag()
                        ParameterInputGuard.commitAll()
                        contextMenu.openResetHeaderMenu(resetSlot, mouse.x, mouse.y)
                        mouse.accepted = true
                    }
                }
            }

            ToolTip.visible: (resetBtn.hovered || rightResetArea.containsMouse) && !contextMenu.opened
            ToolTip.delay: 400
            ToolTip.text: root.controller ? root.controller.trKey("重置这条曲线") : ""
        }
    }

    // 2. 常驻 1:1 正方形曲线画布（最宽 340）
    ToneCurveCanvasItem {
        id: curveCanvas
        objectName: "toneCurveCanvas"
        Layout.fillWidth: true
        Layout.maximumWidth: 340
        Layout.preferredHeight: width
        controller: root.controller
        activeChannel: root.cu ? root.cu.activeChannel : 0
        parametricMode: root.cu ? root.cu.isParametric : false
        interactiveEnabled: root.interactiveReady

        HoverHandler { id: canvasHover }

        ToolTip.visible: canvasHover.hovered && !curveCanvas.dragging && !contextMenu.opened &&
                         root.cu !== null && root.cu.canvasTooltipText.length > 0
        ToolTip.delay: 550
        ToolTip.text: root.cu ? root.cu.canvasTooltipText : ""

        Accessible.role: Accessible.Graphic
        Accessible.name: root.cu ? root.cu.canvasAccessibleName : ""
        Accessible.description: root.cu ? root.cu.canvasAccessibleDescription : ""

        onPointContextMenuRequested: function(px, py, interiorIdx) {
            contextMenu.openPointMenu(curveCanvas, px, py, interiorIdx)
        }
        onParametricContextMenuRequested: function(px, py) {
            contextMenu.openParametricMenu(curveCanvas, px, py)
        }
    }

    // 3A. 点曲线下方：输入 / 输出 0–255 坐标框 + 白色点曲线专有项
    ColumnLayout {
        Layout.fillWidth: true
        visible: root.cu === null || !root.cu.isParametric
        spacing: 8

        ToneCurveCoordinateBar {
            objectName: "toneCurveCoordinateBar"
            Layout.fillWidth: true
            controller: root.controller
            curveTarget: root.cu
            fieldPrefix: "curve"
        }

        // 白色点曲线专有：预设下拉（线性 / 中对比度 / 强对比度 / 自定义）+ 仅作用于明度
        ColumnLayout {
            Layout.fillWidth: true
            visible: root.cu !== null && root.cu.activeTab === 1
            spacing: 8

            Item {
                id: presetRow
                Layout.fillWidth: true
                implicitHeight: presetGrid.implicitHeight

                readonly property int currentPreset: root.cu ? root.cu.pointPreset : 0
                readonly property real comboIdealWidth: Math.min(
                    Math.max(112, presetRow.width),
                    Math.ceil(Math.max(
                        pLinearMetrics.advanceWidth,
                        pMedMetrics.advanceWidth,
                        pStrongMetrics.advanceWidth,
                        pCustomMetrics.advanceWidth
                    )) + 34
                )
                readonly property bool stackPreset: presetRow.width > 0 &&
                    (Math.ceil(presetLabelMetrics.advanceWidth) + comboIdealWidth + 10 > presetRow.width)

                TextMetrics { id: presetLabelMetrics; font.pixelSize: Theme.bodySize; text: root.controller ? root.controller.trKey("点曲线") : "" }
                TextMetrics { id: pLinearMetrics; font.pixelSize: Theme.captionSize + 1; text: root.presetTitle(0) }
                TextMetrics { id: pMedMetrics; font.pixelSize: Theme.captionSize + 1; text: root.presetTitle(1) }
                TextMetrics { id: pStrongMetrics; font.pixelSize: Theme.captionSize + 1; text: root.presetTitle(2) }
                TextMetrics { id: pCustomMetrics; font.pixelSize: Theme.captionSize + 1; text: root.presetTitle(3) }

                Menu {
                    id: presetPopup
                    objectName: "curvePresetPopup"
                    y: presetBtn.height + 2
                    padding: 4
                    implicitWidth: Math.max(
                        presetBtn.width,
                        Math.ceil(Math.max(
                            pLinearMetrics.advanceWidth,
                            pMedMetrics.advanceWidth,
                            pStrongMetrics.advanceWidth,
                            pCustomMetrics.advanceWidth
                        )) + 44
                    )

                    background: Rectangle {
                        radius: Theme.radiusControl
                        color: Theme.popupSurface
                        border.width: 1
                        border.color: Theme.outline
                    }

                    Repeater {
                        model: [0, 1, 2]
                        delegate: MenuItem {
                            id: pItem
                            required property int modelData
                            objectName: "curvePresetOption_" + modelData
                            implicitHeight: 26
                            leftPadding: 10
                            rightPadding: 10
                            readonly property bool activeItem: presetRow.currentPreset === modelData
                            text: root.presetTitle(modelData)
                            onTriggered: if (root.cu) root.cu.applyPointPreset(modelData)

                            contentItem: Text {
                                text: (pItem.activeItem ? "✓ " : "   ") + pItem.text
                                color: pItem.activeItem ? Theme.accent : Theme.foreground
                                font.pixelSize: Theme.captionSize + 1
                                elide: Text.ElideRight
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: Theme.radiusPreview
                                color: pItem.highlighted ? Theme.hoverSurface : "transparent"
                            }
                        }
                    }

                    MenuSeparator {
                        visible: presetRow.currentPreset === 3
                        height: visible ? 9 : 0
                        padding: 4
                        contentItem: Rectangle { implicitHeight: 1; color: Theme.divider }
                    }

                    MenuItem {
                        objectName: "curvePresetOption_custom"
                        visible: presetRow.currentPreset === 3
                        height: visible ? 26 : 0
                        implicitHeight: visible ? 26 : 0
                        enabled: false
                        leftPadding: 10
                        rightPadding: 10
                        text: root.presetTitle(3)
                        contentItem: Text {
                            text: "✓ " + parent.text
                            color: Theme.disabledText
                            font.pixelSize: Theme.captionSize + 1
                            elide: Text.ElideRight
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Item {}
                    }
                }

                GridLayout {
                    id: presetGrid
                    anchors.left: parent.left
                    anchors.right: parent.right
                    columns: presetRow.stackPreset ? 1 : 2
                    columnSpacing: 8
                    rowSpacing: 4

                    Text {
                        objectName: "curvePresetLabel"
                        Layout.fillWidth: !presetRow.stackPreset
                        Layout.preferredWidth: 0
                        text: root.controller ? root.controller.trKey("点曲线") : ""
                        color: Theme.foreground
                        font.pixelSize: Theme.bodySize
                        elide: Text.ElideRight
                        verticalAlignment: Text.AlignVCenter
                    }

                    AbstractButton {
                        id: presetBtn
                        objectName: "curvePresetCombo"
                        Layout.fillWidth: presetRow.stackPreset
                        Layout.preferredWidth: presetRow.comboIdealWidth
                        Layout.alignment: (presetRow.stackPreset ? Qt.AlignLeft : Qt.AlignRight) | Qt.AlignVCenter
                        implicitHeight: 26
                        enabled: root.interactiveReady
                        hoverEnabled: true
                        activeFocusOnTab: true
                        text: root.presetTitle(presetRow.currentPreset)

                        onClicked: {
                            if (root.cu) root.cu.cancelActiveDrag()
                            ParameterInputGuard.commitAll()
                            if (presetPopup.opened) presetPopup.close()
                            else presetPopup.popup(presetBtn, 0, presetBtn.height + 2)
                        }

                        Accessible.role: Accessible.ComboBox
                        Accessible.name: root.controller ? root.controller.trKey("点曲线") : ""
                        Accessible.description: text

                        background: Rectangle {
                            radius: Theme.radiusControl
                            color: presetBtn.down
                                   ? Theme.pressedSurface
                                   : (presetBtn.hovered ? Theme.hoverSurface : Theme.inputSurface)
                            border.width: presetPopup.opened || presetBtn.activeFocus ? 1 : 0
                            border.color: Theme.accent
                        }

                        contentItem: Item {
                            Text {
                                id: presetDisplayText
                                objectName: "curvePresetDisplayText"
                                anchors.left: parent.left
                                anchors.right: chevronIcon.left
                                anchors.leftMargin: 9
                                anchors.rightMargin: 4
                                anchors.verticalCenter: parent.verticalCenter
                                text: presetBtn.text
                                color: presetBtn.enabled ? Theme.foreground : Theme.disabledText
                                font.pixelSize: Theme.captionSize + 1
                                elide: Text.ElideRight
                                verticalAlignment: Text.AlignVCenter
                            }

                            EditorIcon {
                                id: chevronIcon
                                anchors.right: parent.right
                                anchors.rightMargin: 7
                                anchors.verticalCenter: parent.verticalCenter
                                width: 11
                                height: 11
                                kind: "ChevronDown"
                                color: presetBtn.enabled ? Theme.muted : Theme.disabledText
                            }
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Text {
                    objectName: "curveLuminosityLabel"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller ? root.controller.trKey("仅作用于明度") : ""
                    color: Theme.foreground
                    font.pixelSize: Theme.bodySize
                    wrapMode: Text.WordWrap
                }

                DarkSwitch {
                    objectName: "curveLuminositySwitch"
                    enabled: root.interactiveReady
                    checkedState: root.controller !== null && root.controller.toneCurveApplyToLuminosity
                    Accessible.role: Accessible.CheckBox
                    Accessible.name: root.controller ? root.controller.trKey("仅作用于明度") : ""
                    Accessible.checkable: true
                    Accessible.checked: checkedState
                    onToggled: {
                        if (root.cu) root.cu.cancelActiveDrag()
                        ParameterInputGuard.commitAll()
                        root.controller.setToneCurveApplyToLuminosity(checked)
                    }
                }
            }
        }
    }

    // 3B. 参数曲线下方：当前段/分割点读数行 + 四条滑杆（去掉旧三条拆分滑杆）
    ColumnLayout {
        Layout.fillWidth: true
        visible: root.cu !== null && root.cu.isParametric
        spacing: 8

        RowLayout {
            objectName: "curveParametricReadout"
            Layout.fillWidth: true
            Layout.minimumHeight: 22
            spacing: 6

            Text {
                objectName: "curveParametricReadoutLabel"
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.cu ? root.cu.parametricReadoutLabel : ""
                color: (root.cu && root.cu.parametricReadoutActive) ? Theme.foreground : Theme.subtle
                font.pixelSize: Theme.captionSize + 1
                font.weight: (root.cu && root.cu.parametricReadoutActive) ? Font.Medium : Font.Normal
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }

            Text {
                objectName: "curveParametricReadoutValue"
                text: root.cu ? root.cu.parametricReadoutValue : "—"
                color: (root.cu && root.cu.parametricReadoutAccent)
                       ? Theme.accent
                       : ((root.cu && root.cu.parametricReadoutActive) ? Theme.muted : Theme.subtle)
                font.family: "monospace"
                font.pixelSize: Theme.captionSize + 1
                verticalAlignment: Text.AlignVCenter
            }
        }

        ParameterRow {
            objectName: "paramHighlightsSliderRow"
            Layout.fillWidth: true
            enabled: root.interactiveReady
            label: root.controller ? root.controller.trKey("高光") : ""
            value: root.controller ? root.controller.parametricHighlights : 0.0
            from: -100.0; to: 100.0; stepSize: 1.0; keyStep: 1.0; shiftKeyStep: 10.0
            defaultValue: 0.0; decimals: 0; unit: ""
            onValueEdited: function(v, interactive) { root.controller.setParametricHighlights(v, interactive) }
        }

        ParameterRow {
            objectName: "paramLightsSliderRow"
            Layout.fillWidth: true
            enabled: root.interactiveReady
            label: root.controller ? root.controller.trKey("亮部") : ""
            value: root.controller ? root.controller.parametricLights : 0.0
            from: -100.0; to: 100.0; stepSize: 1.0; keyStep: 1.0; shiftKeyStep: 10.0
            defaultValue: 0.0; decimals: 0; unit: ""
            onValueEdited: function(v, interactive) { root.controller.setParametricLights(v, interactive) }
        }

        ParameterRow {
            objectName: "paramDarksSliderRow"
            Layout.fillWidth: true
            enabled: root.interactiveReady
            label: root.controller ? root.controller.trKey("暗部") : ""
            value: root.controller ? root.controller.parametricDarks : 0.0
            from: -100.0; to: 100.0; stepSize: 1.0; keyStep: 1.0; shiftKeyStep: 10.0
            defaultValue: 0.0; decimals: 0; unit: ""
            onValueEdited: function(v, interactive) { root.controller.setParametricDarks(v, interactive) }
        }

        ParameterRow {
            objectName: "paramShadowsSliderRow"
            Layout.fillWidth: true
            enabled: root.interactiveReady
            label: root.controller ? root.controller.trKey("阴影") : ""
            value: root.controller ? root.controller.parametricShadows : 0.0
            from: -100.0; to: 100.0; stepSize: 1.0; keyStep: 1.0; shiftKeyStep: 10.0
            defaultValue: 0.0; decimals: 0; unit: ""
            onValueEdited: function(v, interactive) { root.controller.setParametricShadows(v, interactive) }
        }
    }
}
