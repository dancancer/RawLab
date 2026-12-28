import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "maskComponentEditor"
    required property var controller
    readonly property var lt: controller ? controller.localTools : null
    readonly property int layerIdx: lt ? lt.selectedLayerIndex : -1
    readonly property int compIdx: lt ? lt.selectedComponentIndex : -1
    readonly property var comp: lt ? lt.selectedComponent : ({})
    readonly property int kind: comp && comp.kind !== undefined ? comp.kind : -1

    implicitHeight: col.implicitHeight + 20
    radius: 6
    color: "#22242a"
    border.width: 1
    border.color: "#383a42"

    ColumnLayout {
        id: col
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 10
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("组件参数")
                color: "#eeeef2"
                font.pixelSize: 12
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }

            Row {
                spacing: 3
                Repeater {
                    model: [
                        { op: 0, sym: "+" },
                        { op: 1, sym: "−" },
                        { op: 2, sym: "∩" }
                    ]
                    delegate: Button {
                        required property var modelData
                        implicitWidth: 24
                        implicitHeight: 20
                        focusPolicy: Qt.NoFocus
                        readonly property bool active: root.comp && root.comp.op === modelData.op
                        onClicked: root.lt.setComponentOp(root.layerIdx, root.compIdx, modelData.op)
                        contentItem: Text {
                            text: modelData.sym
                            color: parent.active ? "#252110" : "#d0d0dc"
                            font.family: "monospace"
                            font.pixelSize: 11
                            font.weight: Font.Bold
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 3
                            color: parent.active ? "#f2ce48" : "#1c1e24"
                            border.width: 1
                            border.color: parent.active ? "#f2ce48" : "#3a3c45"
                        }
                    }
                }
            }
        }

        ParameterRow {
            Layout.fillWidth: true
            label: root.controller.trKey("不透明度")
            value: root.comp && root.comp.opacity !== undefined ? root.comp.opacity : 100.0
            from: 0.0
            to: 100.0
            stepSize: 1.0
            defaultValue: 100.0
            decimals: 0
            unit: "%"
            onValueEdited: function(v, interactive) {
                root.lt.setComponentOpacity(root.layerIdx, root.compIdx, v, interactive)
            }
        }

        // Linear Gradient (kind === 0)
        ColumnLayout {
            visible: root.kind === 0
            Layout.fillWidth: true
            spacing: 6
            readonly property var lin: (root.comp && root.comp.linear) ? root.comp.linear : ({ start: {x: 0.5, y: 0.25}, end: {x: 0.5, y: 0.75}, feather: 100 })

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("羽化")
                value: parent.lin.feather !== undefined ? parent.lin.feather : 100.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 100.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const l = parent.lin
                    root.lt.setLinearParams(root.layerIdx, root.compIdx, l.start.x, l.start.y, l.end.x, l.end.y, v, interactive)
                }
            }

            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("在画布上拖动起点、终点或中心控制点调整渐变")
                color: "#888894"
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }
        }

        // Radial Gradient (kind === 1)
        ColumnLayout {
            visible: root.kind === 1
            Layout.fillWidth: true
            spacing: 6
            readonly property var rad: (root.comp && root.comp.radial) ? root.comp.radial : ({ center: {x: 0.5, y: 0.5}, radiusX: 0.25, radiusY: 0.25, rotationDeg: 0, feather: 50, midpoint: 50 })

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("羽化")
                value: parent.rad.feather !== undefined ? parent.rad.feather : 50.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const r = parent.rad
                    root.lt.setRadialParams(root.layerIdx, root.compIdx, r.center.x, r.center.y, r.radiusX, r.radiusY, r.rotationDeg, v, r.midpoint, interactive)
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("中点")
                value: parent.rad.midpoint !== undefined ? parent.rad.midpoint : 50.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const r = parent.rad
                    root.lt.setRadialParams(root.layerIdx, root.compIdx, r.center.x, r.center.y, r.radiusX, r.radiusY, r.rotationDeg, r.feather, v, interactive)
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("旋转角度")
                value: parent.rad.rotationDeg !== undefined ? parent.rad.rotationDeg : 0.0
                from: -180.0
                to: 180.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: "°"
                onValueEdited: function(v, interactive) {
                    const r = parent.rad
                    root.lt.setRadialParams(root.layerIdx, root.compIdx, r.center.x, r.center.y, r.radiusX, r.radiusY, v, r.feather, r.midpoint, interactive)
                }
            }
        }

        ImageMaskSection {
            visible: root.kind === 6
            Layout.fillWidth: true
            controller: root.controller
        }

        // Brush (kind === 2)，图像蒙版上涂抹时也用这些设置
        ColumnLayout {
            visible: root.kind === 2 || root.kind === 6
            Layout.fillWidth: true
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                Button {
                    objectName: "brushPaintModeButton"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    implicitHeight: 24
                    focusPolicy: Qt.NoFocus
                    readonly property bool selected: root.lt && !root.lt.brushErase
                    onClicked: root.lt.setBrushErase(false)
                    contentItem: Text {
                        text: root.controller.trKey("绘制")
                        color: parent.selected ? "#252110" : "#d8d8e2"
                        font.pixelSize: 11
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.selected ? "#f2ce48" : "#1c1e24"
                        border.width: 1
                        border.color: parent.selected ? "#f2ce48" : "#3c3e47"
                    }
                }

                Button {
                    objectName: "brushEraseModeButton"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    implicitHeight: 24
                    focusPolicy: Qt.NoFocus
                    readonly property bool selected: root.lt && root.lt.brushErase
                    onClicked: root.lt.setBrushErase(true)
                    contentItem: Text {
                        text: root.controller.trKey("擦除")
                        color: parent.selected ? "#252110" : "#d8d8e2"
                        font.pixelSize: 11
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.selected ? "#f2ce48" : "#1c1e24"
                        border.width: 1
                        border.color: parent.selected ? "#f2ce48" : "#3c3e47"
                    }
                }
            }

            Text {
                objectName: "brushEraseHint"
                Layout.fillWidth: true
                visible: root.kind === 2 && root.lt.brushErase && root.lt.selectedLayer.components?.some(c => c.kind === 6) === true
                text: root.controller.trKey("这里只擦除此画笔画过的区域。要擦除自动选区，请先选中图像蒙版组件。")
                color: "#888894"
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("笔刷大小")
                value: root.lt ? root.lt.brushRadius * 100.0 : 3.5
                from: 0.2
                to: 50.0
                stepSize: 0.2
                defaultValue: 3.5
                decimals: 1
                unit: "%"
                onValueEdited: function(v, _interactive) { root.lt.setBrushRadius(v / 100.0) }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("羽化")
                value: root.lt ? root.lt.brushFeather : 50.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, _interactive) { root.lt.setBrushFeather(v) }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("流量")
                value: root.lt ? root.lt.brushFlow : 100.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 100.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, _interactive) { root.lt.setBrushFlow(v) }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("浓度")
                value: root.lt ? root.lt.brushDensity : 100.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 100.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, _interactive) { root.lt.setBrushDensity(v) }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("自动边缘蒙版")
                    color: "#c8c8d4"
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }
                DarkSwitch {
                    checkedState: root.lt && root.lt.brushAutoMask
                    onToggled: root.lt.setBrushAutoMask(checked)
                }
            }
        }

        // Luminance Range (kind === 3)
        ColumnLayout {
            visible: root.kind === 3
            Layout.fillWidth: true
            spacing: 6
            readonly property var lr: (root.comp && root.comp.luminanceRange) ? root.comp.luminanceRange : ({ low: 0.55, high: 1.0, lowFeather: 0.12, highFeather: 0.05 })

            Button {
                objectName: "lumaEyedropperButton"
                Layout.fillWidth: true
                implicitHeight: 26
                focusPolicy: Qt.NoFocus
                readonly property bool active: root.lt && root.lt.rangeEyedropperActive
                onClicked: root.lt.setRangeEyedropperActive(!root.lt.rangeEyedropperActive)
                contentItem: RowLayout {
                    spacing: 5
                    EditorIcon { Layout.preferredWidth: 13; Layout.preferredHeight: 13; kind: "Eyedropper"; color: parent.parent.active ? "#252110" : "#d8d8e2" }
                    Text {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        text: root.controller.trKey("画布吸管采样")
                        color: parent.parent.active ? "#252110" : "#eeeef2"
                        font.pixelSize: 11
                        elide: Text.ElideRight
                    }
                }
                background: Rectangle {
                    radius: 4
                    color: parent.active ? "#f2ce48" : (parent.hovered ? "#343740" : "#1c1e24")
                    border.width: 1
                    border.color: parent.active ? "#f2ce48" : "#3c3e47"
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("亮度下限")
                value: parent.lr.low * 100.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 55.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const p = parent.lr
                    root.lt.setLuminanceRange(root.layerIdx, root.compIdx, v / 100.0, Math.max(v / 100.0, p.high), p.lowFeather, p.highFeather, interactive)
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("亮度上限")
                value: parent.lr.high * 100.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 100.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const p = parent.lr
                    root.lt.setLuminanceRange(root.layerIdx, root.compIdx, Math.min(p.low, v / 100.0), v / 100.0, p.lowFeather, p.highFeather, interactive)
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("暗部羽化")
                value: parent.lr.lowFeather * 100.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 12.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const p = parent.lr
                    root.lt.setLuminanceRange(root.layerIdx, root.compIdx, p.low, p.high, v / 100.0, p.highFeather, interactive)
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("亮部羽化")
                value: parent.lr.highFeather * 100.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 5.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const p = parent.lr
                    root.lt.setLuminanceRange(root.layerIdx, root.compIdx, p.low, p.high, p.lowFeather, v / 100.0, interactive)
                }
            }
        }

        // Color Range (kind === 4)
        ColumnLayout {
            visible: root.kind === 4
            Layout.fillWidth: true
            spacing: 6
            readonly property var cr: (root.comp && root.comp.colorRange) ? root.comp.colorRange : ({ srcHue: 210, srcSaturation: 0.5, srcLuminance: 0.5, range: 50, hueRange: 50, satRange: 50, lumRange: 50 })

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Rectangle {
                    Layout.preferredWidth: 26
                    Layout.preferredHeight: 26
                    radius: 4
                    color: {
                        const c = parent.parent.cr
                        const h = (c.srcHue !== undefined ? c.srcHue : 210) / 360.0
                        const s = c.srcSaturation !== undefined ? c.srcSaturation : 0.5
                        const b = c.srcLuminance !== undefined ? c.srcLuminance : 0.5
                        return Qt.hsva(h, Math.max(0.0, Math.min(1.0, s)), Math.max(0.0, Math.min(1.0, b)), 1.0)
                    }
                    border.width: 1
                    border.color: "#eeeef2"
                }

                Button {
                    objectName: "colorEyedropperButton"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    implicitHeight: 26
                    focusPolicy: Qt.NoFocus
                    readonly property bool active: root.lt && root.lt.rangeEyedropperActive
                    onClicked: root.lt.setRangeEyedropperActive(!root.lt.rangeEyedropperActive)
                    contentItem: RowLayout {
                        spacing: 5
                        EditorIcon { Layout.preferredWidth: 13; Layout.preferredHeight: 13; kind: "Eyedropper"; color: parent.parent.active ? "#252110" : "#d8d8e2" }
                        Text {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            text: root.controller.trKey("画布吸管采样")
                            color: parent.parent.active ? "#252110" : "#eeeef2"
                            font.pixelSize: 11
                            elide: Text.ElideRight
                        }
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.active ? "#f2ce48" : (parent.hovered ? "#343740" : "#1c1e24")
                        border.width: 1
                        border.color: parent.active ? "#f2ce48" : "#3c3e47"
                    }
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("颜色范围")
                value: parent.cr.range
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const p = parent.cr
                    root.lt.setColorRange(root.layerIdx, root.compIdx, p.srcHue, p.srcSaturation, p.srcLuminance, v, p.hueRange, p.satRange, p.lumRange, interactive)
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("色相容差")
                value: parent.cr.hueRange
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const p = parent.cr
                    root.lt.setColorRange(root.layerIdx, root.compIdx, p.srcHue, p.srcSaturation, p.srcLuminance, p.range, v, p.satRange, p.lumRange, interactive)
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("饱和度容差")
                value: parent.cr.satRange
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const p = parent.cr
                    root.lt.setColorRange(root.layerIdx, root.compIdx, p.srcHue, p.srcSaturation, p.srcLuminance, p.range, p.hueRange, v, p.lumRange, interactive)
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("明度容差")
                value: parent.cr.lumRange
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const p = parent.cr
                    root.lt.setColorRange(root.layerIdx, root.compIdx, p.srcHue, p.srcSaturation, p.srcLuminance, p.range, p.hueRange, p.satRange, v, interactive)
                }
            }
        }

        // Low-Sat Protect (kind === 5)
        ColumnLayout {
            visible: root.kind === 5
            Layout.fillWidth: true
            spacing: 6
            readonly property var lsp: (root.comp && root.comp.lowSatProtect) ? root.comp.lowSatProtect : ({ threshold: 0.35, feather: 0.25, strength: 100 })

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("阈值")
                value: parent.lsp.threshold * 100.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 35.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const p = parent.lsp
                    root.lt.setLowSatProtect(root.layerIdx, root.compIdx, v / 100.0, p.feather, p.strength, interactive)
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("羽化")
                value: parent.lsp.feather * 100.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 25.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const p = parent.lsp
                    root.lt.setLowSatProtect(root.layerIdx, root.compIdx, p.threshold, v / 100.0, p.strength, interactive)
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("强度")
                value: parent.lsp.strength
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 100.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) {
                    const p = parent.lsp
                    root.lt.setLowSatProtect(root.layerIdx, root.compIdx, p.threshold, p.feather, v, interactive)
                }
            }
        }
    }
}
