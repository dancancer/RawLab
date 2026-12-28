import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "localMasksPanel"
    required property var controller
    readonly property var lt: controller ? controller.localTools : null
    property int pendingComponentOp: 0
    signal manageAiModelRequested()

    spacing: 10

    readonly property var kindMeta: [
        { kind: 0, icon: "LinearMask",     labelKey: "线性渐变" },
        { kind: 1, icon: "RadialMask",     labelKey: "径向渐变" },
        { kind: 2, icon: "BrushMask",      labelKey: "笔刷" },
        { kind: 3, icon: "LuminanceMask",  labelKey: "亮度范围" },
        { kind: 4, icon: "ColorRangeMask", labelKey: "色彩范围" },
        { kind: 5, icon: "LowSatMask",     labelKey: "低饱和保护" }
    ]

    function kindLabel(kind) {
        // 只显示已有的图像蒙版；kindMeta 同时是新建按钮的清单，不能把它加进去。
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

    // Header & Overlay controls card
    Rectangle {
        Layout.fillWidth: true
        implicitHeight: headerCol.implicitHeight + 20
        radius: 6
        color: "#22242a"
        border.width: 1
        border.color: "#383a42"

        ColumnLayout {
            id: headerCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 10
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                EditorIcon {
                    kind: "LocalMask"
                    Layout.preferredWidth: 15
                    Layout.preferredHeight: 15
                    color: root.lt && root.lt.localMasksModified ? "#f2ce48" : "#c6c6d0"
                }

                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("局部蒙版")
                    color: "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }

                Button {
                    objectName: "clearAllMasksButton"
                    visible: root.lt && root.lt.localMasksModified
                    enabled: root.controller.hasPhoto
                    implicitHeight: 22
                    leftPadding: 6
                    rightPadding: 6
                    focusPolicy: Qt.NoFocus
                    onClicked: root.lt.clearAllLocalMasks()
                    contentItem: Text {
                        text: root.controller.trKey("清空")
                        color: "#d4d4de"
                        font.pixelSize: 10
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.hovered ? "#3a3d46" : "#2c2e36"
                        border.width: 1
                        border.color: "#444750"
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Button {
                    objectName: "toggleMaskOverlayButton"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    implicitHeight: 26
                    focusPolicy: Qt.NoFocus
                    enabled: root.controller.hasPhoto && root.lt
                    readonly property bool active: root.lt && root.lt.showMaskOverlay
                    onClicked: root.lt.toggleMaskOverlay()
                    ToolTip.visible: hovered
                    ToolTip.delay: 450
                    // 按键已经写在按钮上。
                    ToolTip.text: root.controller.trKey("显示或隐藏洋红色的蒙版区域，不影响调整效果 (O)").replace(" (O)", "")

                    contentItem: RowLayout {
                        spacing: 5
                        Rectangle {
                            Layout.preferredWidth: 8
                            Layout.preferredHeight: 8
                            radius: 4
                            color: parent.parent.active ? "#ff26bf" : "#6a6a76"
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            text: root.controller.trKey("蒙版叠加") + " (O)"
                            color: parent.parent.active ? "#eeeef2" : "#b1b1bc"
                            font.pixelSize: 11
                            elide: Text.ElideRight
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.active ? "#3a2538" : (parent.hovered ? "#343740" : "#1c1e24")
                        border.width: 1
                        border.color: parent.active ? "#ff26bf" : "#3c3e47"
                    }
                }

                Button {
                    objectName: "toggleMaskPinsButton"
                    Layout.preferredWidth: 74
                    implicitHeight: 26
                    focusPolicy: Qt.NoFocus
                    enabled: root.controller.hasPhoto && root.lt
                    readonly property bool active: root.lt && root.lt.showMaskPins
                    onClicked: root.lt.setShowMaskPins(!root.lt.showMaskPins)

                    contentItem: Text {
                        text: root.controller.trKey("控制点")
                        color: parent.active ? "#f2ce48" : "#b1b1bc"
                        font.pixelSize: 11
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.active ? "#21f2ce48" : (parent.hovered ? "#343740" : "#1c1e24")
                        border.width: 1
                        border.color: parent.active ? "#73f2ce48" : "#3c3e47"
                    }
                }
            }

            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("新建蒙版")
                color: "#b1b1bc"
                font.pixelSize: 10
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
                    delegate: Button {
                        required property var modelData
                        objectName: "addMaskLayerButton_" + modelData.kind
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        implicitHeight: 28
                        leftPadding: 6
                        rightPadding: 6
                        focusPolicy: Qt.NoFocus
                        enabled: root.controller.hasPhoto && root.lt && root.lt.layerCount < 16
                        onClicked: root.lt.addLayerWithComponent(modelData.kind)

                        contentItem: RowLayout {
                            spacing: 4
                            EditorIcon {
                                Layout.preferredWidth: 12
                                Layout.preferredHeight: 12
                                kind: modelData.icon
                                color: "#d8d8e2"
                            }
                            Text {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 0
                                text: root.controller.trKey(modelData.labelKey)
                                color: "#eeeef2"
                                font.pixelSize: 10
                                elide: Text.ElideRight
                                verticalAlignment: Text.AlignVCenter
                            }
                        }
                        background: Rectangle {
                            radius: 4
                            color: parent.hovered ? "#353944" : "#1c1e24"
                            border.width: 1
                            border.color: "#3c3e47"
                        }
                    }
                }
            }
        }
    }

    // Empty hint
    Rectangle {
        visible: !root.lt || root.lt.layerCount === 0
        Layout.fillWidth: true
        implicitHeight: emptyLabel.implicitHeight + 20
        radius: 6
        color: "#1f2126"
        border.width: 1
        border.color: "#32343c"

        Text {
            id: emptyLabel
            anchors.fill: parent
            anchors.margins: 10
            text: root.controller.trKey("暂无局部蒙版图层。点击「新建蒙版」添加线性渐变、径向渐变、画笔或范围蒙版。")
            color: "#9898a6"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
    }

    // Layer stack card
    Rectangle {
        visible: root.lt && root.lt.layerCount > 0
        Layout.fillWidth: true
        implicitHeight: stackCol.implicitHeight + 20
        radius: 6
        color: "#22242a"
        border.width: 1
        border.color: "#383a42"

        ColumnLayout {
            id: stackCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 10
            spacing: 8

            Repeater {
                model: root.lt ? root.lt.layers : []
                delegate: Rectangle {
                    id: layerRow
                    required property var modelData
                    required property int index
                    objectName: "maskLayerRow_" + index
                    readonly property bool selected: root.lt && root.lt.selectedLayerIndex === index
                    Layout.fillWidth: true
                    implicitHeight: 34
                    radius: 4
                    color: selected ? "#2e323c" : "#1b1d22"
                    border.width: 1
                    border.color: selected ? "#f2ce48" : "#34363f"

                    MouseArea {
                        anchors.fill: parent
                        onClicked: root.lt.setSelectedLayerIndex(layerRow.index)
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
                            text: (layerRow.modelData.name || (root.controller.trKey("蒙版") + " " + (layerRow.index + 1))) +
                                  (layerRow.modelData.inverted ? (" · " + root.controller.trKey("反选")) : "")
                            color: layerRow.selected ? "#f2ce48" : "#eeeef2"
                            font.pixelSize: 11
                            font.weight: layerRow.selected ? Font.DemiBold : Font.Normal
                            elide: Text.ElideRight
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
                            objectName: "duplicateLayerButton_" + layerRow.index
                            implicitWidth: 24
                            implicitHeight: 24
                            iconKind: "Duplicate"
                            iconSize: 13
                            tooltipText: root.controller.trKey("复制蒙版")
                            onClicked: {
                                root.lt.setSelectedLayerIndex(layerRow.index)
                                root.lt.duplicateSelectedLayer()
                            }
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
                    }
                }
            }

            LayerOffNotice {
                Layout.fillWidth: true
                visible: root.lt && root.lt.selectedLayerIndex >= 0 && root.lt.selectedLayer.enabled === false
                controller: root.controller
            }

            // Selected layer amount & components
            ParameterRow {
                visible: root.lt && root.lt.selectedLayerIndex >= 0
                Layout.fillWidth: true
                iconKind: "Strength"
                label: root.controller.trKey("蒙版强度")
                value: root.lt && root.lt.selectedLayer.amount !== undefined ? root.lt.selectedLayer.amount : 100.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 100.0
                decimals: 0
                unit: "%"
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
                color: "#333640"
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
                    delegate: Button {
                        required property var modelData
                        objectName: "pendingOpButton_" + modelData.op
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        implicitHeight: 22
                        focusPolicy: Qt.NoFocus
                        readonly property bool selected: root.pendingComponentOp === modelData.op
                        onClicked: root.pendingComponentOp = modelData.op
                        contentItem: Text {
                            text: root.controller.trKey(modelData.labelKey)
                            color: parent.selected ? "#252110" : "#d0d0dc"
                            font.pixelSize: 10
                            font.weight: parent.selected ? Font.DemiBold : Font.Normal
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            elide: Text.ElideRight
                        }
                        background: Rectangle {
                            radius: 3
                            color: parent.selected ? "#f2ce48" : (parent.hovered ? "#343740" : "#1c1e24")
                            border.width: 1
                            border.color: parent.selected ? "#f2ce48" : "#3a3c45"
                        }
                    }
                }
            }

            Flow {
                visible: root.lt && root.lt.selectedLayerIndex >= 0
                Layout.fillWidth: true
                spacing: 4

                Repeater {
                    model: root.kindMeta
                    delegate: Button {
                        required property var modelData
                        objectName: "addCompButton_" + modelData.kind
                        implicitHeight: 22
                        leftPadding: 6
                        rightPadding: 6
                        focusPolicy: Qt.NoFocus
                        onClicked: root.lt.addComponentToSelectedLayer(modelData.kind, root.pendingComponentOp)
                        contentItem: Text {
                            text: root.opBadge(root.pendingComponentOp) + " " + root.controller.trKey(modelData.labelKey)
                            color: "#d8d8e2"
                            font.pixelSize: 10
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 3
                            color: parent.hovered ? "#353944" : "#1c1e24"
                            border.width: 1
                            border.color: "#3a3c45"
                        }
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
                    radius: 4
                    color: selected ? "#2d313b" : "#191b20"
                    border.width: 1
                    border.color: selected ? "#73f2ce48" : "#2f3139"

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
                            color: "#f2ce48"
                            font.family: "monospace"
                            font.pixelSize: 12
                            font.weight: Font.Bold
                        }

                        EditorIcon {
                            Layout.preferredWidth: 13
                            Layout.preferredHeight: 13
                            kind: root.kindIcon(compRow.modelData.kind)
                            color: compRow.selected ? "#f2ce48" : "#b8b8c4"
                        }

                        Text {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            text: root.kindLabel(compRow.modelData.kind)
                            color: compRow.selected ? "#eeeef2" : "#c6c6d0"
                            font.pixelSize: 11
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
