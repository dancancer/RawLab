import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 无外框局部蒙版控制区（承载在 InspectorDock 的“局部 -> 局部蒙版”可折叠分区内）。
ColumnLayout {
    id: root
    objectName: "localMasksPanel"
    required property var controller
    readonly property var lt: controller ? controller.localTools : null
    property int pendingComponentOp: 0
    signal manageAiModelRequested()

    spacing: 8

    readonly property var kindMeta: [
        { kind: 0, icon: "LinearMask",     labelKey: "线性渐变" },
        { kind: 1, icon: "RadialMask",     labelKey: "径向渐变" },
        { kind: 2, icon: "BrushMask",      labelKey: "笔刷" },
        { kind: 3, icon: "LuminanceMask",  labelKey: "亮度范围" },
        { kind: 4, icon: "ColorRangeMask", labelKey: "色彩范围" },
        { kind: 5, icon: "LowSatMask",     labelKey: "低饱和保护" }
    ]

    function kindLabel(kind) {
        if (kind === 6) return root.controller.trKey("图像蒙版")
        for (let i = 0; i < kindMeta.length; ++i) {
            if (kindMeta[i].kind === kind) return root.controller.trKey(kindMeta[i].labelKey)
        }
        return root.controller.trKey("蒙版")
    }

    function kindIcon(kind) {
        for (let i = 0; i < kindMeta.length; ++i) {
            if (kindMeta[i].kind === kind) return kindMeta[i].icon
        }
        return "LocalMask"
    }

    function opBadge(op) {
        if (op === 1) return "−"
        if (op === 2) return "∩"
        return "+"
    }

    // 蒙版叠加 / 控制点 / 清空
    RowLayout {
        Layout.fillWidth: true
        spacing: 5

        Button {
            objectName: "toggleMaskOverlayButton"
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            implicitHeight: Theme.compactHeight
            leftPadding: 8
            rightPadding: 8
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            enabled: root.controller.hasPhoto && root.lt
            readonly property bool active: root.lt && root.lt.showMaskOverlay
            onClicked: root.lt.toggleMaskOverlay()
            ToolTip.visible: hovered
            ToolTip.delay: 450
            ToolTip.text: root.controller.trKey("显示或隐藏洋红色的蒙版区域，不影响调整效果 (O)").replace(" (O)", "")

            contentItem: RowLayout {
                spacing: 5
                Rectangle {
                    Layout.preferredWidth: 8
                    Layout.preferredHeight: 8
                    radius: 4
                    color: parent.parent.active ? "#ff26bf" : Theme.subtle
                }
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("蒙版叠加") + " (O)"
                    color: parent.parent.active ? Theme.foreground : Theme.muted
                    font.pixelSize: Theme.captionSize
                    elide: Text.ElideRight
                    verticalAlignment: Text.AlignVCenter
                }
            }
            background: Rectangle {
                radius: Theme.radiusControl
                color: parent.active ? "#3a2538" : (parent.hovered ? Theme.hoverSurface : Theme.raisedSurface)
            }
        }

        FlatButton {
            objectName: "toggleMaskPinsButton"
            Layout.preferredWidth: 68
            compact: true
            enabled: root.controller.hasPhoto && root.lt
            selected: root.lt && root.lt.showMaskPins
            text: root.controller.trKey("控制点")
            onClicked: root.lt.setShowMaskPins(!root.lt.showMaskPins)
        }

        FlatButton {
            objectName: "clearAllMasksButton"
            visible: root.lt && root.lt.localMasksModified
            enabled: root.controller.hasPhoto
            compact: true
            text: root.controller.trKey("清空")
            onClicked: root.lt.clearAllLocalMasks()
        }
    }

    Text {
        Layout.fillWidth: true
        text: root.controller.trKey("新建蒙版")
        color: Theme.muted
        font.pixelSize: Theme.captionSize
        font.weight: Font.Medium
    }

    SubjectSelectRow {
        Layout.fillWidth: true
        visible: !root.controller.localTools.object.open
        controller: root.controller
        onManageAiModelRequested: root.manageAiModelRequested()
    }

    ObjectSelectRow {
        Layout.fillWidth: true
        visible: root.controller.localTools.object.open || root.controller.localTools.object.noticeText.length > 0
        controller: root.controller
        onManageAiModelRequested: root.manageAiModelRequested()
    }

    GridLayout {
        Layout.fillWidth: true
        columns: 2
        columnSpacing: 5
        rowSpacing: 5

        Repeater {
            model: root.kindMeta
            delegate: FlatButton {
                required property var modelData
                objectName: "addMaskLayerButton_" + modelData.kind
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                compact: true
                implicitHeight: Theme.controlHeight
                enabled: root.controller.hasPhoto && root.lt && root.lt.layerCount < 16
                iconKind: modelData.icon
                iconSize: 12
                text: root.controller.trKey(modelData.labelKey)
                onClicked: root.lt.addLayerWithComponent(modelData.kind)
            }
        }
    }

    // Empty hint
    Text {
        visible: !root.lt || root.lt.layerCount === 0
        Layout.fillWidth: true
        text: root.controller.trKey("暂无局部蒙版图层。点击「新建蒙版」添加线性渐变、径向渐变、画笔或范围蒙版。")
        color: Theme.subtle
        font.pixelSize: Theme.captionSize
        wrapMode: Text.WordWrap
    }

    MaskLayerActionMenu {
        id: layerActionMenu
        controller: root.controller
    }

    // Layer stack
    ColumnLayout {
        visible: root.lt && root.lt.layerCount > 0
        Layout.fillWidth: true
        spacing: 8

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.divider }

        MaskIsolationBanner {
            Layout.fillWidth: true
            visible: root.lt && root.lt.isolatingLayer
            controller: root.controller
        }

        Repeater {
            model: root.lt ? root.lt.layers : []
            delegate: Rectangle {
                id: layerRow
                required property var modelData
                required property int index
                objectName: "maskLayerRow_" + index
                readonly property bool selected: root.lt && root.lt.selectedLayerIndex === index
                readonly property bool isolated: root.lt && root.lt.isolatedLayerIndex === index
                readonly property bool dimmedByIsolation: root.lt && root.lt.isolatingLayer && !isolated
                Layout.fillWidth: true
                implicitHeight: 34
                radius: Theme.radiusControl
                color: selected ? Theme.selectedSurface : (isolated ? "#2e2818" : Theme.raisedSurface)
                border.width: isolated ? 1 : 0
                border.color: isolated ? Theme.accentBorder : "transparent"
                opacity: dimmedByIsolation ? 0.55 : 1.0

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onClicked: function(mouse) {
                        if (mouse.button === Qt.RightButton) {
                            layerActionMenu.openForLayer(layerRow.index, layerRow, mouse.x, mouse.y)
                        } else {
                            root.lt.setSelectedLayerIndex(layerRow.index)
                        }
                    }
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    spacing: 4

                    DarkSwitch {
                        objectName: "maskLayerEnable_" + layerRow.index
                        checkedState: layerRow.modelData.enabled
                        onToggled: root.lt.setLayerEnabled(layerRow.index, checked)
                        ToolTip.visible: hovered
                        ToolTip.delay: 450
                        ToolTip.text: root.controller.trKey(layerRow.modelData.enabled ? "停用此图层的调整" : "启用此图层的调整")
                    }

                    Text {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        text: (layerRow.modelData.name || root.controller.trKey("蒙版 {0}").replace("{0}", layerRow.index + 1)) +
                              (layerRow.modelData.inverted ? (" · " + root.controller.trKey("反选")) : "")
                        color: layerRow.selected ? Theme.accent : Theme.foreground
                        font.pixelSize: Theme.captionSize
                        font.weight: (layerRow.selected || layerRow.isolated) ? Font.DemiBold : Font.Normal
                        elide: Text.ElideRight
                    }

                    EditorIcon {
                        objectName: "maskLayerIsolatedBadge_" + layerRow.index
                        visible: layerRow.isolated
                        Layout.preferredWidth: 12
                        Layout.preferredHeight: 12
                        kind: "Eye"
                        color: Theme.accent
                    }

                    ToolbarIconButton {
                        objectName: "invertLayerButton_" + layerRow.index
                        implicitWidth: 24
                        implicitHeight: 24
                        iconKind: "Invert"
                        iconSize: 13
                        active: layerRow.modelData.inverted
                        tooltipText: root.controller.trKey("反选蒙版")
                        onClicked: root.lt.setLayerInverted(layerRow.index, !layerRow.modelData.inverted)
                    }

                    ToolbarIconButton {
                        objectName: "deleteLayerButton_" + layerRow.index
                        implicitWidth: 24
                        implicitHeight: 24
                        iconKind: "Trash"
                        iconSize: 13
                        tooltipText: root.controller.trKey("删除")
                        onClicked: root.lt.removeLayer(layerRow.index)
                    }

                    ToolbarIconButton {
                        id: moreLayerButton
                        objectName: "moreLayerButton_" + layerRow.index
                        implicitWidth: 24
                        implicitHeight: 24
                        iconKind: "More"
                        iconSize: 13
                        focusPolicy: Qt.TabFocus
                        active: layerActionMenu.opened && layerActionMenu.targetLayerIndex === layerRow.index
                        tooltipText: root.controller.trKey("更多图层操作")
                        Accessible.role: Accessible.Button
                        Accessible.name: root.controller.trKey("更多图层操作")
                        onClicked: layerActionMenu.openForLayer(
                            layerRow.index,
                            moreLayerButton,
                            moreLayerButton.width - layerActionMenu.implicitWidth,
                            moreLayerButton.height + 2
                        )
                    }
                }
            }
        }

        LayerOffNotice {
            Layout.fillWidth: true
            visible: root.lt && root.lt.selectedLayerIndex >= 0 && root.lt.selectedLayer.enabled === false &&
                     root.lt.isolatedLayerIndex !== root.lt.selectedLayerIndex
            controller: root.controller
        }

        ParameterRow {
            visible: root.lt && root.lt.selectedLayerIndex >= 0
            Layout.fillWidth: true
            label: root.controller.trKey("蒙版强度")
            value: root.lt && root.lt.selectedLayer.amount !== undefined ? root.lt.selectedLayer.amount : 100.0
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 100.0; decimals: 0; unit: "%"
            onValueEdited: function(v, interactive) {
                if (root.lt && root.lt.selectedLayerIndex >= 0) {
                    root.lt.setLayerAmount(root.lt.selectedLayerIndex, v, interactive)
                }
            }
        }

        Rectangle {
            visible: root.lt && root.lt.selectedLayerIndex >= 0
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.divider
        }

        // Boolean op selector + add component buttons
        RowLayout {
            visible: root.lt && root.lt.selectedLayerIndex >= 0
            Layout.fillWidth: true
            spacing: 4

            Repeater {
                model: [
                    { op: 0, labelKey: "添加" },
                    { op: 1, labelKey: "减去" },
                    { op: 2, labelKey: "相交" }
                ]
                delegate: FlatButton {
                    required property var modelData
                    objectName: "pendingOpButton_" + modelData.op
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    compact: true
                    implicitHeight: 24
                    selected: root.pendingComponentOp === modelData.op
                    text: root.controller.trKey(modelData.labelKey)
                    onClicked: root.pendingComponentOp = modelData.op
                }
            }
        }

        Flow {
            visible: root.lt && root.lt.selectedLayerIndex >= 0
            Layout.fillWidth: true
            spacing: 4

            Repeater {
                model: root.kindMeta
                delegate: FlatButton {
                    required property var modelData
                    objectName: "addCompButton_" + modelData.kind
                    compact: true
                    implicitHeight: 24
                    text: root.opBadge(root.pendingComponentOp) + " " + root.controller.trKey(modelData.labelKey)
                    onClicked: root.lt.addComponentToSelectedLayer(modelData.kind, root.pendingComponentOp)
                }
            }
        }

        // Selected layer component list
        Repeater {
            model: (root.lt && root.lt.selectedLayer && root.lt.selectedLayer.components) ? root.lt.selectedLayer.components : []
            delegate: Rectangle {
                id: compRow
                required property var modelData
                required property int index
                objectName: "maskCompRow_" + index
                readonly property bool selected: root.lt && root.lt.selectedComponentIndex === index
                Layout.fillWidth: true
                implicitHeight: 30
                radius: Theme.radiusSmall
                color: selected ? Theme.selectedSurface : Theme.inputSurface

                MouseArea {
                    anchors.fill: parent
                    onClicked: root.lt.setSelectedComponentIndex(compRow.index)
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 4
                    spacing: 5

                    DarkSwitch {
                        objectName: "maskCompEnable_" + compRow.index
                        checkedState: compRow.modelData.enabled
                        onToggled: root.lt.setComponentEnabled(root.lt.selectedLayerIndex, compRow.index, checked)
                        ToolTip.visible: hovered
                        ToolTip.delay: 450
                        ToolTip.text: root.controller.trKey(compRow.modelData.enabled ? "停用此组件" : "启用此组件")
                    }

                    Text {
                        text: root.opBadge(compRow.modelData.op)
                        color: Theme.accent
                        font.family: "monospace"
                        font.pixelSize: Theme.captionSize
                        font.weight: Font.Bold
                    }

                    EditorIcon {
                        Layout.preferredWidth: 13
                        Layout.preferredHeight: 13
                        kind: root.kindIcon(compRow.modelData.kind)
                        color: compRow.selected ? Theme.accent : Theme.muted
                    }

                    Text {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        text: root.kindLabel(compRow.modelData.kind)
                        color: compRow.selected ? Theme.foreground : Theme.muted
                        font.pixelSize: Theme.captionSize
                        elide: Text.ElideRight
                    }

                    ToolbarIconButton {
                        implicitWidth: 22
                        implicitHeight: 22
                        iconKind: "Invert"
                        iconSize: 12
                        active: compRow.modelData.inverted
                        tooltipText: root.controller.trKey("反选组件")
                        onClicked: root.lt.setComponentInverted(root.lt.selectedLayerIndex, compRow.index, !compRow.modelData.inverted)
                    }

                    ToolbarIconButton {
                        implicitWidth: 22
                        implicitHeight: 22
                        iconKind: "Trash"
                        iconSize: 12
                        tooltipText: root.controller.trKey("删除")
                        onClicked: root.lt.removeComponent(root.lt.selectedLayerIndex, compRow.index)
                    }
                }
            }
        }
    }

    // Selected Component Editor
    MaskComponentEditor {
        Layout.fillWidth: true
        visible: root.lt && root.lt.selectedLayerIndex >= 0 && root.lt.selectedComponentIndex >= 0
        controller: root.controller
    }

    // Selected Layer 15 Local Adjustments + Local Tone Curve
    MaskAdjustmentsEditor {
        Layout.fillWidth: true
        visible: root.lt && root.lt.selectedLayerIndex >= 0
        controller: root.controller
    }
}
