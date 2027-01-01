import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "effectsPanel"

    required property var controller
    spacing: 0

    readonly property bool atmosphereModified: root.controller.atmosphereModified
    readonly property bool vignetteModified: root.controller.vignetteModified
    readonly property bool vignetteActive: Math.abs(root.controller.vignetteAmount) > 0.01
    readonly property bool grainModified: root.controller.grainModified
    readonly property bool halationModified: root.controller.halationModified
    readonly property bool halationActive: root.controller.halationAmount > 0.01
    readonly property bool bloomModified: root.controller.bloomModified
    readonly property bool bloomActive: root.controller.bloomAmount > 0.01

    // 1. 清晰度、去朦胧、纹理（按 Mac 顺序置顶，无外框）
    ColumnLayout {
        objectName: "atmosphereCard"
        Layout.fillWidth: true
        Layout.bottomMargin: 8
        spacing: 10

        ParameterRow {
            objectName: "claritySliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("清晰度")
            value: root.controller.clarity
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(newValue, interactive) { root.controller.setClarity(newValue, interactive) }
        }

        ParameterRow {
            objectName: "dehazeSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("去朦胧")
            value: root.controller.dehaze
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(newValue, interactive) { root.controller.setDehaze(newValue, interactive) }
        }

        ParameterRow {
            objectName: "textureSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("纹理")
            value: root.controller.texture
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(newValue, interactive) { root.controller.setTexture(newValue, interactive) }
        }
    }

    // 2. 暗角
    CollapsibleSection {
        objectName: "vignetteCard"
        Layout.fillWidth: true
        headerObjectName: "effectsVignetteSectionHeader"
        title: root.controller.trKey("暗角")
        modified: root.vignetteModified
        expanded: true
        contentSpacing: 10

        headerTrailing: ToolbarIconButton {
            objectName: "resetVignetteButton"
            visible: root.vignetteModified
            implicitWidth: 24
            implicitHeight: 24
            iconKind: "Reset"
            iconSize: 13
            enabled: root.controller.hasPhoto && root.vignetteModified
            tooltipText: root.controller.trKey("重置暗角")
            onClicked: root.controller.resetVignette()
        }

        ParameterRow {
            objectName: "vignetteAmountSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("强度")
            value: root.controller.vignetteAmount
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setVignetteAmount(newValue, interactive) }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: root.vignetteActive
            spacing: 10

            ParameterRow {
                objectName: "vignetteMidpointSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("中点")
                value: root.controller.vignetteMidpoint
                from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 50.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setVignetteMidpoint(newValue, interactive) }
            }

            ParameterRow {
                objectName: "vignetteRoundnessSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("圆度")
                value: root.controller.vignetteRoundness
                from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setVignetteRoundness(newValue, interactive) }
            }

            ParameterRow {
                objectName: "vignetteFeatherSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("羽化")
                value: root.controller.vignetteFeather
                from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 50.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setVignetteFeather(newValue, interactive) }
            }

            ParameterRow {
                objectName: "vignetteHighlightsSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto && root.controller.vignetteAmount < 0.0
                label: root.controller.trKey("高光保护")
                value: root.controller.vignetteHighlights
                from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setVignetteHighlights(newValue, interactive) }
            }
        }
    }

    // 3. 颗粒
    CollapsibleSection {
        objectName: "grainCard"
        Layout.fillWidth: true
        headerObjectName: "effectsGrainSectionHeader"
        title: root.controller.trKey("颗粒")
        modified: root.grainModified
        expanded: true
        contentSpacing: 10

        headerTrailing: ToolbarIconButton {
            objectName: "resetGrainButton"
            visible: root.grainModified
            implicitWidth: 24
            implicitHeight: 24
            iconKind: "Reset"
            iconSize: 13
            enabled: root.controller.hasPhoto && root.grainModified
            tooltipText: root.controller.trKey("重置颗粒")
            onClicked: root.controller.resetGrain()
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 4
            Repeater {
                model: [
                    { preset: 0, label: "自定义" },
                    { preset: 1, label: "135 胶片" },
                    { preset: 2, label: "120 中画幅" }
                ]
                delegate: FlatButton {
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    compact: true
                    selected: root.controller.grainFormatPreset === modelData.preset
                    text: root.controller.trKey(modelData.label)
                    onClicked: root.controller.setGrainFormatPreset(modelData.preset)
                }
            }
        }

        ParameterRow {
            objectName: "grainAmountSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("强度")
            value: root.controller.grainAmount
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setGrainAmount(newValue, interactive) }
        }

        ParameterRow {
            objectName: "grainSizeSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("大小")
            value: root.controller.grainSize
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 25.0; decimals: 0; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setGrainSize(newValue, interactive) }
        }

        ParameterRow {
            objectName: "grainRoughnessSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("粗糙度")
            value: root.controller.grainRoughness
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 50.0; decimals: 0; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setGrainRoughness(newValue, interactive) }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 4
            Repeater {
                model: [
                    { curve: 0, label: "传统曲线" },
                    { curve: 1, label: "负片非对称" }
                ]
                delegate: FlatButton {
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    compact: true
                    selected: root.controller.grainToneCurve === modelData.curve
                    text: root.controller.trKey(modelData.label)
                    onClicked: root.controller.setGrainToneCurve(modelData.curve)
                }
            }
        }
    }

    // 4. 光晕
    CollapsibleSection {
        objectName: "opticsCard"
        Layout.fillWidth: true
        headerObjectName: "effectsHalationSectionHeader"
        title: root.controller.trKey("光晕")
        modified: root.halationModified
        expanded: true
        contentSpacing: 10

        headerTrailing: ToolbarIconButton {
            objectName: "resetHalationButton"
            visible: root.halationModified
            implicitWidth: 24
            implicitHeight: 24
            iconKind: "Reset"
            iconSize: 13
            enabled: root.controller.hasPhoto && root.halationModified
            tooltipText: root.controller.trKey("重置光晕")
            onClicked: root.controller.resetHalation()
        }

        ParameterRow {
            objectName: "halationAmountSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("光晕强度")
            value: root.controller.halationAmount
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setHalationAmount(newValue, interactive) }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: root.halationActive
            spacing: 10

            ParameterRow {
                objectName: "halationThresholdSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("光晕阈值")
                value: root.controller.halationThreshold
                from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 75.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setHalationThreshold(newValue, interactive) }
            }

            ParameterRow {
                objectName: "halationRadiusSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("光晕半径")
                value: root.controller.halationRadius
                from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 35.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setHalationRadius(newValue, interactive) }
            }

            ParameterRow {
                objectName: "halationHueSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("光晕色相")
                value: root.controller.halationHue
                from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setHalationHue(newValue, interactive) }
            }
        }
    }

    // 5. 柔光（Bloom，按 Mac 独立分区）
    CollapsibleSection {
        Layout.fillWidth: true
        headerObjectName: "effectsBloomSectionHeader"
        title: root.controller.trKey("柔光")
        modified: root.bloomModified
        expanded: true
        contentSpacing: 10

        headerTrailing: ToolbarIconButton {
            objectName: "resetBloomButton"
            visible: root.bloomModified
            implicitWidth: 24
            implicitHeight: 24
            iconKind: "Reset"
            iconSize: 13
            enabled: root.controller.hasPhoto && root.bloomModified
            tooltipText: root.controller.trKey("重置辉光")
            onClicked: root.controller.resetBloom()
        }

        ParameterRow {
            objectName: "bloomAmountSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("辉光强度")
            value: root.controller.bloomAmount
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setBloomAmount(newValue, interactive) }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: root.bloomActive
            spacing: 10

            ParameterRow {
                objectName: "bloomThresholdSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("辉光阈值")
                value: root.controller.bloomThreshold
                from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 70.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setBloomThreshold(newValue, interactive) }
            }

            ParameterRow {
                objectName: "bloomRadiusSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("辉光半径")
                value: root.controller.bloomRadius
                from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 40.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setBloomRadius(newValue, interactive) }
            }
        }
    }
}
