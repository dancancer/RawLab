import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "detailPanel"

    required property var controller
    signal manageAiModelRequested()
    spacing: 12

    // 1. Capture Sharpening v2 (RAW front-end optical RL deconvolution)
    CaptureSharpeningCard {
        Layout.fillWidth: true
        controller: root.controller
    }

    // 2. Creative Sharpening (Sharpen v2)
    Rectangle {
        objectName: "creativeSharpeningCard"
        Layout.fillWidth: true
        implicitHeight: sharpenCol.implicitHeight + 20
        radius: 6
        color: "#212124"
        border.width: 1
        border.color: root.controller.sharpeningModified ? "#55f2ce48" : "#36363b"

        ColumnLayout {
            id: sharpenCol
            anchors.fill: parent
            anchors.margins: 10
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    kind: "Sharpening"
                    color: root.controller.sharpeningModified ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("创意锐化")
                    color: root.controller.sharpeningModified ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }
                ToolbarIconButton {
                    objectName: "resetSharpeningButton"
                    implicitWidth: 22
                    implicitHeight: 22
                    iconKind: "Reset"
                    iconSize: 13
                    enabled: root.controller.hasPhoto && root.controller.sharpeningModified
                    tooltipText: root.controller.trKey("重置锐化")
                    onClicked: root.controller.resetSharpening()
                }
            }

            ParameterRow {
                objectName: "sharpeningAmountSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "Sharpening"
                label: root.controller.trKey("锐化")
                value: root.controller.sharpening * 100.0
                from: 0.0
                to: 200.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: "%"
                onValueEdited: function(newValue, interactive) {
                    root.controller.setSharpening(newValue / 100.0, interactive)
                }
            }

            ParameterRow {
                objectName: "sharpenV2RadiusSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("半径")
                value: root.controller.sharpenV2Radius
                from: 0.5
                to: 3.0
                stepSize: 0.1
                defaultValue: 1.0
                decimals: 1
                unit: "px"
                onValueEdited: function(newValue, interactive) {
                    root.controller.setSharpenV2Radius(newValue, interactive)
                }
            }

            ParameterRow {
                objectName: "sharpenV2DetailSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("细节")
                value: root.controller.sharpenV2Detail
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 25.0
                decimals: 0
                unit: "%"
                onValueEdited: function(newValue, interactive) {
                    root.controller.setSharpenV2Detail(newValue, interactive)
                }
            }

            ParameterRow {
                objectName: "sharpenV2MaskingSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("蒙版")
                value: root.controller.sharpenV2Masking
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: "%"
                onValueEdited: function(newValue, interactive) {
                    root.controller.setSharpenV2Masking(newValue, interactive)
                }
            }

            Button {
                objectName: "sharpenMaskPreviewButton"
                Layout.fillWidth: true
                implicitHeight: 26
                enabled: root.controller.hasPhoto
                focusPolicy: Qt.NoFocus
                readonly property bool active: root.controller.sharpenMaskPreviewActive
                onClicked: root.controller.setSharpenMaskPreview(!active)
                contentItem: Row {
                    spacing: 5
                    anchors.centerIn: parent
                    EditorIcon {
                        width: 13
                        height: 13
                        anchors.verticalCenter: parent.verticalCenter
                        kind: "Inspection"
                        color: parent.parent.active ? "#252110" : "#eeeef2"
                    }
                    Text {
                        text: root.controller.trKey("蒙版预览")
                        color: parent.parent.active ? "#252110" : "#eeeef2"
                        font.pixelSize: 11
                        font.weight: parent.parent.active ? Font.DemiBold : Font.Medium
                        anchors.verticalCenter: parent.verticalCenter
                    }
                }
                background: Rectangle {
                    radius: 4
                    color: parent.active ? "#f2ce48" : (parent.hovered ? "#3a3c43" : "#1c1c1f")
                    border.width: 1
                    border.color: parent.active ? "#f2ce48" : "#444449"
                }
            }
        }
    }

    // 3. AI Denoise (RAW only)
    AiDenoiseSection {
        Layout.fillWidth: true
        controller: root.controller
        onManageModelRequested: root.manageAiModelRequested()
    }

    // 4. Denoise (Wavelet + Chroma + RAW FBDD)
    Rectangle {
        objectName: "denoiseCard"
        Layout.fillWidth: true
        implicitHeight: denoiseCol.implicitHeight + 20
        radius: 6
        color: "#212124"
        border.width: 1
        border.color: root.controller.denoiseModified ? "#55f2ce48" : "#36363b"

        ColumnLayout {
            id: denoiseCol
            anchors.fill: parent
            anchors.margins: 10
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    kind: "Denoise"
                    color: root.controller.denoiseModified ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("降噪")
                    color: root.controller.denoiseModified ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }
                ToolbarIconButton {
                    objectName: "resetDenoiseButton"
                    implicitWidth: 22
                    implicitHeight: 22
                    iconKind: "Reset"
                    iconSize: 13
                    enabled: root.controller.hasPhoto && root.controller.denoiseModified
                    // 与 Mac 相同，这里也会重置 AI 降噪，所以要写明。
                    readonly property bool includesAi: root.controller.ai.requested || root.controller.ai.qualityMode ||
                                                       root.controller.ai.strength !== 100
                    tooltipText: root.controller.trKey(includesAi ? "重置全部降噪设置，并关闭 AI 降噪" : "重置降噪")
                    onClicked: root.controller.resetDenoise()
                }
                DarkSwitch {
                    objectName: "waveletEnabledSwitch"
                    checkedState: root.controller.waveletEnabled
                    enabled: root.controller.hasPhoto && !root.controller.ai.active
                    onToggled: root.controller.setWaveletEnabled(checked)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                visible: root.controller.waveletEnabled
                enabled: !root.controller.ai.active
                opacity: enabled ? 1.0 : 0.6
                spacing: 4

                Repeater {
                    model: [
                        { id: "light", label: "轻微" },
                        { id: "detail", label: "细节优先" },
                        { id: "clean", label: "去噪优先" },
                        { id: "custom", label: "自定义" }
                    ]
                    delegate: Button {
                        required property var modelData
                        readonly property bool selected: root.controller.waveletPreset === modelData.id
                        Layout.fillWidth: true
                        implicitHeight: 24
                        focusPolicy: Qt.NoFocus
                        onClicked: root.controller.applyWaveletPreset(modelData.id)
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
                objectName: "waveletLumaSliderRow"
                Layout.fillWidth: true
                visible: root.controller.waveletEnabled
                enabled: root.controller.hasPhoto && !root.controller.ai.active
                label: root.controller.trKey("亮度降噪")
                value: root.controller.waveletLuma
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setWaveletLuma(newValue, interactive)
                }
            }

            ParameterRow {
                objectName: "waveletChromaSliderRow"
                Layout.fillWidth: true
                visible: root.controller.waveletEnabled
                enabled: root.controller.hasPhoto && !root.controller.ai.active
                label: root.controller.trKey("色彩降噪")
                value: root.controller.waveletChroma
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 46.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setWaveletChroma(newValue, interactive)
                }
            }

            ParameterRow {
                objectName: "waveletCoarseSliderRow"
                Layout.fillWidth: true
                visible: root.controller.waveletEnabled
                enabled: root.controller.hasPhoto && !root.controller.ai.active
                label: root.controller.trKey("粗色斑抑制")
                value: root.controller.waveletCoarse
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setWaveletCoarse(newValue, interactive)
                }
            }

            // Chroma Denoise
            ColumnLayout {
                Layout.fillWidth: true
                enabled: !root.controller.ai.active
                opacity: enabled ? 1.0 : 0.6
                spacing: 4
                Text {
                    text: root.controller.trKey("色度降噪")
                    color: "#b1b1bc"
                    font.pixelSize: 11
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 4
                    Repeater {
                        model: [
                            { mode: 0, label: "停用" },
                            { mode: 1, label: "细节优先" },
                            { mode: 2, label: "去噪优先" }
                        ]
                        delegate: Button {
                            required property var modelData
                            readonly property bool selected: root.controller.chromaDenoise === modelData.mode
                            Layout.fillWidth: true
                            implicitHeight: 24
                            focusPolicy: Qt.NoFocus
                            onClicked: root.controller.setChromaDenoise(modelData.mode)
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

            // RAW FBDD Noise Reduction (RAW only when supported)
            ColumnLayout {
                Layout.fillWidth: true
                visible: root.controller.supportsRawNoiseReduction
                enabled: !root.controller.ai.active
                opacity: enabled ? 1.0 : 0.6
                spacing: 4
                Text {
                    text: root.controller.trKey("RAW 降噪")
                    color: "#b1b1bc"
                    font.pixelSize: 11
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 4
                    Repeater {
                        model: [
                            { level: 0, label: "停用" },
                            { level: 1, label: "轻度" },
                            { level: 2, label: "强度" }
                        ]
                        delegate: Button {
                            required property var modelData
                            readonly property bool selected: root.controller.rawNoiseReduction === modelData.level
                            Layout.fillWidth: true
                            implicitHeight: 24
                            focusPolicy: Qt.NoFocus
                            onClicked: root.controller.setRawNoiseReduction(modelData.level)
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
    }
}
