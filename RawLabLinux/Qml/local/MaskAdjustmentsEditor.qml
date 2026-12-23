import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "maskAdjustmentsEditor"
    required property var controller
    readonly property var lt: controller ? controller.localTools : null
    readonly property int layerIdx: lt ? lt.selectedLayerIndex : -1
    readonly property var adj: (lt && lt.selectedLayer && lt.selectedLayer.adjustments) ? lt.selectedLayer.adjustments : ({})

    implicitHeight: col.implicitHeight + 20
    radius: 6
    color: "#22242a"
    border.width: 1
    border.color: "#383a42"

    function setAdj(field, val, interactive) {
        if (root.lt && root.layerIdx >= 0) {
            root.lt.setLocalAdjustment(root.layerIdx, field, val, interactive)
        }
    }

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

            EditorIcon {
                kind: "Adjust"
                Layout.preferredWidth: 14
                Layout.preferredHeight: 14
                color: !root.adj.isDefault ? "#f2ce48" : "#c6c6d0"
            }

            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("局部调整")
                color: "#eeeef2"
                font.pixelSize: 12
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }

            Button {
                objectName: "resetLocalAdjustmentsButton"
                visible: root.adj && root.adj.isDefault === false
                implicitHeight: 22
                leftPadding: 6
                rightPadding: 6
                focusPolicy: Qt.NoFocus
                onClicked: root.lt.resetLayerAdjustments(root.layerIdx)
                contentItem: Text {
                    text: root.controller.trKey("重置")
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

        // Tone (6)
        ParameterRow {
            objectName: "localExposureRow"
            Layout.fillWidth: true
            iconKind: "Exposure"
            label: root.controller.trKey("曝光")
            value: root.adj.exposureEv || 0.0
            from: -4.0; to: 4.0; stepSize: 0.05; defaultValue: 0.0; decimals: 2; unit: "EV"
            onValueEdited: function(v, i) { root.setAdj("exposureEv", v, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Contrast"
            label: root.controller.trKey("对比度")
            value: (root.adj.contrast || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("contrast", v / 100.0, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Highlights"
            label: root.controller.trKey("高光")
            value: (root.adj.highlights || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("highlights", v / 100.0, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Shadows"
            label: root.controller.trKey("阴影")
            value: (root.adj.shadows || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("shadows", v / 100.0, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "WhitePoint"
            label: root.controller.trKey("白色色阶")
            value: (root.adj.whitePoint || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("whitePoint", v / 100.0, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "BlackPoint"
            label: root.controller.trKey("黑色色阶")
            value: (root.adj.blackPoint || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("blackPoint", v / 100.0, i) }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#333640" }

        // Local Tone Curve (C ABI sampled polyline)
        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            EditorIcon {
                kind: "ToneCurve"
                Layout.preferredWidth: 13
                Layout.preferredHeight: 13
                color: root.adj.toneCurveCustom ? "#f2ce48" : "#b1b1bc"
            }

            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("局部曲线")
                color: "#d8d8e2"
                font.pixelSize: 11
                font.weight: Font.Medium
                elide: Text.ElideRight
            }

            Button {
                visible: root.adj.toneCurveCustom === true
                implicitHeight: 20
                leftPadding: 6; rightPadding: 6
                focusPolicy: Qt.NoFocus
                onClicked: root.lt.resetLocalToneCurve(root.layerIdx)
                contentItem: Text { text: root.controller.trKey("重置"); color: "#d4d4de"; font.pixelSize: 10; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 3; color: parent.hovered ? "#3a3d46" : "#2a2c34"; border.width: 1; border.color: "#43464f" }
            }

            DarkSwitch {
                objectName: "localCurveSwitch"
                checkedState: root.adj.toneCurveCustom === true
                onToggled: root.lt.setLocalToneCurveCustom(root.layerIdx, checked)
            }
        }

        Rectangle {
            id: localCurveBox
            visible: root.adj.toneCurveCustom === true
            Layout.fillWidth: true
            Layout.preferredHeight: 152
            radius: 4
            color: "#181a1f"
            border.width: 1
            border.color: "#383b44"
            clip: true

            Canvas {
                id: localCurveCanvas
                objectName: "localToneCurveCanvas"
                anchors.fill: parent
                anchors.margins: 8
                property var curvePoints: root.adj.toneCurvePoints || []
                onCurvePointsChanged: requestPaint()
                onWidthChanged: requestPaint()
                onHeightChanged: requestPaint()

                onPaint: {
                    const ctx = getContext("2d")
                    ctx.clearRect(0, 0, width, height)
                    ctx.strokeStyle = "#2d3038"
                    ctx.lineWidth = 1
                    for (let i = 1; i <= 3; ++i) {
                        const gx = width * i / 4
                        const gy = height * i / 4
                        ctx.beginPath(); ctx.moveTo(gx, 0); ctx.lineTo(gx, height); ctx.stroke()
                        ctx.beginPath(); ctx.moveTo(0, gy); ctx.lineTo(width, gy); ctx.stroke()
                    }
                    ctx.strokeStyle = "#454854"
                    ctx.beginPath(); ctx.moveTo(0, height); ctx.lineTo(width, 0); ctx.stroke()

                    if (!root.lt || root.layerIdx < 0) return
                    const poly = root.lt.sampleLocalToneCurvePolyline(root.layerIdx, 129)
                    if (poly && poly.length >= 2) {
                        ctx.strokeStyle = "#f2ce48"
                        ctx.lineWidth = 2
                        ctx.beginPath()
                        for (let i = 0; i < poly.length; ++i) {
                            const px = poly[i].x * width
                            const py = (1.0 - poly[i].y) * height
                            if (i === 0) ctx.moveTo(px, py)
                            else ctx.lineTo(px, py)
                        }
                        ctx.stroke()
                    }
                    const pts = curvePoints || []
                    for (let i = 0; i < pts.length; ++i) {
                        const px = pts[i].x * width
                        const py = (1.0 - pts[i].y) * height
                        ctx.fillStyle = "#181a1f"
                        ctx.strokeStyle = "#f2ce48"
                        ctx.lineWidth = 1.8
                        ctx.beginPath()
                        ctx.arc(px, py, 4.5, 0, Math.PI * 2)
                        ctx.fill()
                        ctx.stroke()
                    }
                }
            }

            MouseArea {
                anchors.fill: localCurveCanvas
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                property int dragIndex: -1

                function hitPoint(mx, my) {
                    const pts = localCurveCanvas.curvePoints || []
                    for (let i = 0; i < pts.length; ++i) {
                        const dx = mx - pts[i].x * width
                        const dy = my - (1.0 - pts[i].y) * height
                        if (dx * dx + dy * dy <= 144) return i
                    }
                    return -1
                }

                onPressed: function(mouse) {
                    if (!root.lt || root.layerIdx < 0 || width <= 1 || height <= 1) return
                    const hit = hitPoint(mouse.x, mouse.y)
                    if (mouse.button === Qt.RightButton) {
                        if (hit >= 0) root.lt.removeLocalToneCurvePoint(root.layerIdx, hit)
                        return
                    }
                    const nx = Math.max(0.0, Math.min(1.0, mouse.x / width))
                    const ny = Math.max(0.0, Math.min(1.0, 1.0 - mouse.y / height))
                    if (hit >= 0) {
                        dragIndex = hit
                    } else {
                        dragIndex = root.lt.insertLocalToneCurvePoint(root.layerIdx, nx, ny, true)
                    }
                }
                onPositionChanged: function(mouse) {
                    if (dragIndex < 0 || !pressed || !root.lt || root.layerIdx < 0) return
                    const nx = Math.max(0.0, Math.min(1.0, mouse.x / width))
                    const ny = Math.max(0.0, Math.min(1.0, 1.0 - mouse.y / height))
                    root.lt.moveLocalToneCurvePoint(root.layerIdx, dragIndex, nx, ny, true)
                }
                onReleased: function(mouse) {
                    if (dragIndex >= 0 && root.lt && root.layerIdx >= 0) {
                        const nx = Math.max(0.0, Math.min(1.0, mouse.x / width))
                        const ny = Math.max(0.0, Math.min(1.0, 1.0 - mouse.y / height))
                        root.lt.moveLocalToneCurvePoint(root.layerIdx, dragIndex, nx, ny, false)
                    }
                    dragIndex = -1
                }
                onDoubleClicked: function(mouse) {
                    const hit = hitPoint(mouse.x, mouse.y)
                    if (hit >= 0 && root.lt && root.layerIdx >= 0) {
                        root.lt.removeLocalToneCurvePoint(root.layerIdx, hit)
                    }
                }
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#333640" }

        // Color (4)
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Temperature"
            label: root.controller.trKey("色温")
            value: root.adj.temperature || 0.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
            onValueEdited: function(v, i) { root.setAdj("temperature", v, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Tint"
            label: root.controller.trKey("色调")
            value: root.adj.tint || 0.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
            onValueEdited: function(v, i) { root.setAdj("tint", v, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Saturation"
            label: root.controller.trKey("饱和度")
            value: (root.adj.saturation || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("saturation", v / 100.0, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Hsl"
            label: root.controller.trKey("色相偏移")
            value: root.adj.hueShift || 0.0
            from: -180.0; to: 180.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "°"
            onValueEdited: function(v, i) { root.setAdj("hueShift", v, i) }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#333640" }

        // Presence & Detail (5)
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Texture"
            label: root.controller.trKey("纹理")
            value: (root.adj.texture || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("texture", v / 100.0, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Clarity"
            label: root.controller.trKey("清晰度")
            value: (root.adj.clarity || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("clarity", v / 100.0, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Dehaze"
            label: root.controller.trKey("去朦胧")
            value: (root.adj.dehaze || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("dehaze", v / 100.0, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Sharpening"
            label: root.controller.trKey("锐化")
            value: (root.adj.sharpening || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("sharpening", v / 100.0, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Denoise"
            label: root.controller.trKey("降噪")
            value: (root.adj.denoise || 0.0) * 100.0
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("denoise", v / 100.0, i) }
        }
    }
}
