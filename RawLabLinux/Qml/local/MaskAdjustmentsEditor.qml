import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "maskAdjustmentsEditor"
    required property var controller
    readonly property var lt: controller ? controller.localTools : null
    readonly property int layerIdx: lt ? lt.selectedLayerIndex : -1
    readonly property var adj: (lt && lt.selectedLayer && lt.selectedLayer.adjustments) ? lt.selectedLayer.adjustments : ({})

    spacing: 8

    function setAdj(field, val, interactive) {
        if (root.lt && root.layerIdx >= 0) {
            root.lt.setLocalAdjustment(root.layerIdx, field, val, interactive)
        }
    }

    Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.divider }

    RowLayout {
        Layout.fillWidth: true
        spacing: 6

        Text {
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            text: root.controller.trKey("局部调整")
            color: Theme.foreground
            font.pixelSize: Theme.bodySize
            font.weight: Font.DemiBold
            elide: Text.ElideRight
        }

        FlatButton {
            objectName: "resetLocalAdjustmentsButton"
            visible: root.adj && root.adj.isDefault === false
            compact: true
            implicitHeight: 22
            leftPadding: 7
            rightPadding: 7
            text: root.controller.trKey("重置")
            onClicked: root.lt.resetLayerAdjustments(root.layerIdx)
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
            label: root.controller.trKey("白场")
            value: (root.adj.whitePoint || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("whitePoint", v / 100.0, i) }
        }
        ParameterRow {
            Layout.fillWidth: true
            label: root.controller.trKey("黑场")
            value: (root.adj.blackPoint || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("blackPoint", v / 100.0, i) }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.divider }

        // Local Tone Curve (与主曲线共用的 1:1 正方形白色点曲线与 0–255 输入/输出框)
        ColumnLayout {
            id: localCurveSection
            objectName: "localToneCurveSection"
            Layout.fillWidth: true
            Layout.maximumWidth: 340
            spacing: 8

            readonly property var mc: root.lt ? root.lt.maskCurve : null
            readonly property bool curveInteractive: root.controller && root.controller.hasPhoto &&
                                                     root.layerIdx >= 0 &&
                                                     !(root.controller.agent && root.controller.agent.takeoverLocked)

            ToneCurveContextMenu {
                id: localCurveMenu
                objectName: "localToneCurveContextMenu"
                controller: root.controller
                curveTarget: localCurveSection.mc
                showResetAll: false
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("局部曲线")
                    color: Theme.foreground
                    font.pixelSize: Theme.bodySize
                    font.weight: Font.Medium
                    elide: Text.ElideRight
                }

                Rectangle {
                    objectName: "localCurveModifiedDot"
                    visible: localCurveSection.mc !== null && localCurveSection.mc.activeTabModified
                    width: 5
                    height: 5
                    radius: 2.5
                    color: Theme.accent
                }

                AbstractButton {
                    id: localResetBtn
                    objectName: "localCurveResetButton"
                    implicitWidth: 26
                    implicitHeight: 24
                    enabled: localCurveSection.curveInteractive &&
                             localCurveSection.mc !== null &&
                             localCurveSection.mc.activeTabModified
                    hoverEnabled: true
                    activeFocusOnTab: true
                    onClicked: if (localCurveSection.mc) localCurveSection.mc.resetActiveTab()

                    ToolTip.visible: hovered
                    ToolTip.delay: 400
                    ToolTip.text: root.controller.trKey("重置这条曲线")

                    Accessible.role: Accessible.Button
                    Accessible.name: root.controller.trKey("重置这条曲线")

                    background: Rectangle {
                        radius: 12
                        color: localResetBtn.enabled && localResetBtn.down
                               ? Theme.pressedSurface
                               : (localResetBtn.enabled && localResetBtn.hovered ? Theme.hoverSurface : "transparent")
                        border.width: localResetBtn.activeFocus ? 1 : 0
                        border.color: "#a6f2ce48"
                    }

                    contentItem: Item {
                        EditorIcon {
                            anchors.centerIn: parent
                            width: 13
                            height: 13
                            kind: "Reset"
                            color: localResetBtn.enabled ? Theme.foreground : "#73848490"
                        }
                    }
                }
            }

            ToneCurveCanvasItem {
                id: localCurveCanvas
                objectName: "localToneCurveCanvas"
                Layout.fillWidth: true
                Layout.maximumWidth: 340
                Layout.preferredHeight: width
                controller: root.controller
                localMaskMode: true
                interactiveEnabled: localCurveSection.curveInteractive

                HoverHandler { id: localCanvasHover }

                ToolTip.visible: localCanvasHover.hovered && !localCurveCanvas.dragging && !localCurveMenu.opened &&
                                 localCurveSection.mc !== null && localCurveSection.mc.canvasTooltipText.length > 0
                ToolTip.delay: 550
                ToolTip.text: localCurveSection.mc ? localCurveSection.mc.canvasTooltipText : ""

                Accessible.role: Accessible.Graphic
                Accessible.name: localCurveSection.mc ? localCurveSection.mc.canvasAccessibleName : ""
                Accessible.description: localCurveSection.mc ? localCurveSection.mc.canvasAccessibleDescription : ""

                onPointContextMenuRequested: function(px, py, interiorIdx) {
                    localCurveMenu.openPointMenu(localCurveCanvas, px, py, interiorIdx)
                }
            }

            ToneCurveCoordinateBar {
                objectName: "localToneCurveCoordinateBar"
                Layout.fillWidth: true
                controller: root.controller
                curveTarget: localCurveSection.mc
                fieldPrefix: "localCurve"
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
            label: root.controller.trKey("降噪")
            value: (root.adj.denoise || 0.0) * 100.0
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(v, i) { root.setAdj("denoise", v / 100.0, i) }
        }
}
