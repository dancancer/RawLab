import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "effectsPanel"

    required property var controller
    spacing: 12

    readonly property bool atmosphereModified: root.controller.atmosphereModified
    readonly property bool vignetteModified: root.controller.vignetteModified
    readonly property bool vignetteActive: Math.abs(root.controller.vignetteAmount) > 0.01
    readonly property bool grainModified: root.controller.grainModified
    readonly property bool halationModified: root.controller.halationModified
    readonly property bool halationActive: root.controller.halationAmount > 0.01
    readonly property bool bloomModified: root.controller.bloomModified
    readonly property bool bloomActive: root.controller.bloomAmount > 0.01

    // 1. Atmosphere (Texture / Clarity / Dehaze)
    Rectangle {
        objectName: "atmosphereCard"
        Layout.fillWidth: true
        implicitHeight: atmCol.implicitHeight + 20
        radius: 6
        color: "#212124"
        border.width: 1
        border.color: root.atmosphereModified ? "#55f2ce48" : "#36363b"

        ColumnLayout {
            id: atmCol
            anchors.fill: parent
            anchors.margins: 10
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    kind: "Clarity"
                    color: root.atmosphereModified ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("氛围")
                    color: root.atmosphereModified ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }
                ToolbarIconButton {
                    objectName: "resetAtmosphereButton"
                    implicitWidth: 22
                    implicitHeight: 22
                    iconKind: "Reset"
                    iconSize: 13
                    enabled: root.controller.hasPhoto && root.atmosphereModified
                    tooltipText: root.controller.trKey("重置氛围")
                    onClicked: root.controller.resetAtmosphere()
                }
            }

            ParameterRow {
                objectName: "textureSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "Texture"
                label: root.controller.trKey("纹理")
                value: root.controller.texture
                from: -100.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: "%"
                onValueEdited: function(newValue, interactive) {
                    root.controller.setTexture(newValue, interactive)
                }
            }

            ParameterRow {
                objectName: "claritySliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "Clarity"
                label: root.controller.trKey("清晰度")
                value: root.controller.clarity
                from: -100.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: "%"
                onValueEdited: function(newValue, interactive) {
                    root.controller.setClarity(newValue, interactive)
                }
            }

            ParameterRow {
                objectName: "dehazeSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "Dehaze"
                label: root.controller.trKey("去朦胧")
                value: root.controller.dehaze
                from: -100.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: "%"
                onValueEdited: function(newValue, interactive) {
                    root.controller.setDehaze(newValue, interactive)
                }
            }
        }
    }

    // 2. Post-Crop Vignette
    Rectangle {
        objectName: "vignetteCard"
        Layout.fillWidth: true
        implicitHeight: vigCol.implicitHeight + 20
        radius: 6
        color: "#212124"
        border.width: 1
        border.color: root.vignetteModified ? "#55f2ce48" : "#36363b"

        ColumnLayout {
            id: vigCol
            anchors.fill: parent
            anchors.margins: 10
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    kind: "Vignette"
                    color: root.vignetteModified ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("暗角")
                    color: root.vignetteModified ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }
                ToolbarIconButton {
                    objectName: "resetVignetteButton"
                    implicitWidth: 22
                    implicitHeight: 22
                    iconKind: "Reset"
                    iconSize: 13
                    enabled: root.controller.hasPhoto && root.vignetteModified
                    tooltipText: root.controller.trKey("重置暗角")
                    onClicked: root.controller.resetVignette()
                }
            }

            ParameterRow {
                objectName: "vignetteAmountSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "Vignette"
                label: root.controller.trKey("强度")
                value: root.controller.vignetteAmount
                from: -100.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setVignetteAmount(newValue, interactive)
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: root.vignetteActive
                spacing: 8

                ParameterRow {
                    objectName: "vignetteMidpointSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto
                    label: root.controller.trKey("中点")
                    value: root.controller.vignetteMidpoint
                    from: 0.0
                    to: 100.0
                    stepSize: 1.0
                    defaultValue: 50.0
                    decimals: 0
                    unit: ""
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setVignetteMidpoint(newValue, interactive)
                    }
                }

                ParameterRow {
                    objectName: "vignetteRoundnessSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto
                    label: root.controller.trKey("圆度")
                    value: root.controller.vignetteRoundness
                    from: -100.0
                    to: 100.0
                    stepSize: 1.0
                    defaultValue: 0.0
                    decimals: 0
                    unit: ""
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setVignetteRoundness(newValue, interactive)
                    }
                }

                ParameterRow {
                    objectName: "vignetteFeatherSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto
                    label: root.controller.trKey("羽化")
                    value: root.controller.vignetteFeather
                    from: 0.0
                    to: 100.0
                    stepSize: 1.0
                    defaultValue: 50.0
                    decimals: 0
                    unit: ""
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setVignetteFeather(newValue, interactive)
                    }
                }

                ParameterRow {
                    objectName: "vignetteHighlightsSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto && root.controller.vignetteAmount < 0.0
                    label: root.controller.trKey("高光保护")
                    value: root.controller.vignetteHighlights
                    from: 0.0
                    to: 100.0
                    stepSize: 1.0
                    defaultValue: 0.0
                    decimals: 0
                    unit: ""
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setVignetteHighlights(newValue, interactive)
                    }
                }
            }
        }
    }

    // 3. Film Grain
    Rectangle {
        objectName: "grainCard"
        Layout.fillWidth: true
        implicitHeight: grainCol.implicitHeight + 20
        radius: 6
        color: "#212124"
        border.width: 1
        border.color: root.grainModified ? "#55f2ce48" : "#36363b"

        ColumnLayout {
            id: grainCol
            anchors.fill: parent
            anchors.margins: 10
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    kind: "Grain"
                    color: root.grainModified ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("胶片颗粒")
                    color: root.grainModified ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }
                ToolbarIconButton {
                    objectName: "resetGrainButton"
                    implicitWidth: 22
                    implicitHeight: 22
                    iconKind: "Reset"
                    iconSize: 13
                    enabled: root.controller.hasPhoto && root.grainModified
                    tooltipText: root.controller.trKey("重置颗粒")
                    onClicked: root.controller.resetGrain()
                }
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
                    delegate: Button {
                        required property var modelData
                        readonly property bool selected: root.controller.grainFormatPreset === modelData.preset
                        Layout.fillWidth: true
                        implicitHeight: 24
                        focusPolicy: Qt.NoFocus
                        onClicked: root.controller.setGrainFormatPreset(modelData.preset)
                        contentItem: Text {
                            text: root.controller.trKey(modelData.label)
                            color: parent.selected ? "#252110" : "#eeeef2"
                            font.pixelSize: 10
                            font.weight: parent.selected ? Font.DemiBold : Font.Medium
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 4
                            color: parent.selected ? "#f2ce48" : (parent.hovered ? "#3a3c43" : "#1c1c1f")
                            border.width: 1
                            border.color: parent.selected ? "#f2ce48" : "#444449"
                        }
                    }
                }
            }

            ParameterRow {
                objectName: "grainAmountSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "Grain"
                label: root.controller.trKey("强度")
                value: root.controller.grainAmount
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setGrainAmount(newValue, interactive)
                }
            }

            ParameterRow {
                objectName: "grainSizeSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("大小")
                value: root.controller.grainSize
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 25.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setGrainSize(newValue, interactive)
                }
            }

            ParameterRow {
                objectName: "grainRoughnessSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("粗糙度")
                value: root.controller.grainRoughness
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setGrainRoughness(newValue, interactive)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                Repeater {
                    model: [
                        { curve: 0, label: "传统曲线" },
                        { curve: 1, label: "负片非对称" }
                    ]
                    delegate: Button {
                        required property var modelData
                        readonly property bool selected: root.controller.grainToneCurve === modelData.curve
                        Layout.fillWidth: true
                        implicitHeight: 24
                        focusPolicy: Qt.NoFocus
                        onClicked: root.controller.setGrainToneCurve(modelData.curve)
                        contentItem: Text {
                            text: root.controller.trKey(modelData.label)
                            color: parent.selected ? "#252110" : "#eeeef2"
                            font.pixelSize: 10
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 4
                            color: parent.selected ? "#f2ce48" : (parent.hovered ? "#3a3c43" : "#1c1c1f")
                            border.width: 1
                            border.color: parent.selected ? "#f2ce48" : "#444449"
                        }
                    }
                }
            }
        }
    }

    // 4. Halation & Bloom (Standalone Film Optics)
    Rectangle {
        objectName: "opticsCard"
        Layout.fillWidth: true
        implicitHeight: optCol.implicitHeight + 20
        radius: 6
        color: "#212124"
        border.width: 1
        border.color: (root.halationModified || root.bloomModified) ? "#55f2ce48" : "#36363b"

        ColumnLayout {
            id: optCol
            anchors.fill: parent
            anchors.margins: 10
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    kind: "Halation"
                    color: root.halationModified ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("光晕")
                    color: root.halationModified ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }
                ToolbarIconButton {
                    objectName: "resetHalationButton"
                    implicitWidth: 22
                    implicitHeight: 22
                    iconKind: "Reset"
                    iconSize: 13
                    enabled: root.controller.hasPhoto && root.halationModified
                    tooltipText: root.controller.trKey("重置光晕")
                    onClicked: root.controller.resetHalation()
                }
            }

            ParameterRow {
                objectName: "halationAmountSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "Halation"
                label: root.controller.trKey("光晕强度")
                value: root.controller.halationAmount
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setHalationAmount(newValue, interactive)
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: root.halationActive
                spacing: 8

                ParameterRow {
                    objectName: "halationThresholdSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto
                    label: root.controller.trKey("光晕阈值")
                    value: root.controller.halationThreshold
                    from: 0.0
                    to: 100.0
                    stepSize: 1.0
                    defaultValue: 75.0
                    decimals: 0
                    unit: ""
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setHalationThreshold(newValue, interactive)
                    }
                }

                ParameterRow {
                    objectName: "halationRadiusSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto
                    label: root.controller.trKey("光晕半径")
                    value: root.controller.halationRadius
                    from: 0.0
                    to: 100.0
                    stepSize: 1.0
                    defaultValue: 35.0
                    decimals: 0
                    unit: ""
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setHalationRadius(newValue, interactive)
                    }
                }

                ParameterRow {
                    objectName: "halationHueSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto
                    label: root.controller.trKey("光晕色相")
                    value: root.controller.halationHue
                    from: -100.0
                    to: 100.0
                    stepSize: 1.0
                    defaultValue: 0.0
                    decimals: 0
                    unit: ""
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setHalationHue(newValue, interactive)
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: "#36363b"
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    kind: "Bloom"
                    color: root.bloomModified ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("辉光")
                    color: root.bloomModified ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }
                ToolbarIconButton {
                    objectName: "resetBloomButton"
                    implicitWidth: 22
                    implicitHeight: 22
                    iconKind: "Reset"
                    iconSize: 13
                    enabled: root.controller.hasPhoto && root.bloomModified
                    tooltipText: root.controller.trKey("重置辉光")
                    onClicked: root.controller.resetBloom()
                }
            }

            ParameterRow {
                objectName: "bloomAmountSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "Bloom"
                label: root.controller.trKey("辉光强度")
                value: root.controller.bloomAmount
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setBloomAmount(newValue, interactive)
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: root.bloomActive
                spacing: 8

                ParameterRow {
                    objectName: "bloomThresholdSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto
                    label: root.controller.trKey("辉光阈值")
                    value: root.controller.bloomThreshold
                    from: 0.0
                    to: 100.0
                    stepSize: 1.0
                    defaultValue: 70.0
                    decimals: 0
                    unit: ""
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setBloomThreshold(newValue, interactive)
                    }
                }

                ParameterRow {
                    objectName: "bloomRadiusSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto
                    label: root.controller.trKey("辉光半径")
                    value: root.controller.bloomRadius
                    from: 0.0
                    to: 100.0
                    stepSize: 1.0
                    defaultValue: 40.0
                    decimals: 0
                    unit: ""
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setBloomRadius(newValue, interactive)
                    }
                }
            }
        }
    }
}
