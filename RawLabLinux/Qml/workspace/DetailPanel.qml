import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 细节面板（按 Mac 分区顺序：捕获锐化 [RAW 前端] -> 降噪 -> 锐化 [后段]）。
ColumnLayout {
    id: root
    objectName: "detailPanel"

    required property var controller
    signal manageAiModelRequested()
    spacing: 0

    // 1. 捕获锐化（RAW 前端）
    CaptureSharpeningCard {
        Layout.fillWidth: true
        controller: root.controller
    }

    // 2. 降噪（含 AI 降噪与传统小波/色度/RAW 降噪）
    CollapsibleSection {
        Layout.fillWidth: true
        showTopDivider: root.controller.supportsCaptureSharpening
        headerObjectName: "detailDenoiseSectionHeader"
        title: root.controller.trKey("降噪")
        modified: root.controller.denoiseModified
        expanded: true
        contentSpacing: 10

        headerTrailing: RowLayout {
            spacing: 4
            ToolbarIconButton {
                objectName: "resetDenoiseButton"
                visible: root.controller.denoiseModified
                implicitWidth: 24
                implicitHeight: 24
                iconKind: "Reset"
                iconSize: 13
                enabled: root.controller.hasPhoto && root.controller.denoiseModified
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

        // AI Denoise (RAW only)
        AiDenoiseSection {
            Layout.fillWidth: true
            controller: root.controller
            onManageModelRequested: root.manageAiModelRequested()
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.divider
        }

        ColumnLayout {
            objectName: "denoiseCard"
            Layout.fillWidth: true
            spacing: 10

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
                    delegate: FlatButton {
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        compact: true
                        selected: root.controller.waveletPreset === modelData.id
                        text: root.controller.trKey(modelData.label)
                        onClicked: root.controller.applyWaveletPreset(modelData.id)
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
                from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setWaveletLuma(newValue, interactive) }
            }

            ParameterRow {
                objectName: "waveletChromaSliderRow"
                Layout.fillWidth: true
                visible: root.controller.waveletEnabled
                enabled: root.controller.hasPhoto && !root.controller.ai.active
                label: root.controller.trKey("色彩降噪")
                value: root.controller.waveletChroma
                from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 46.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setWaveletChroma(newValue, interactive) }
            }

            ParameterRow {
                objectName: "waveletCoarseSliderRow"
                Layout.fillWidth: true
                visible: root.controller.waveletEnabled
                enabled: root.controller.hasPhoto && !root.controller.ai.active
                label: root.controller.trKey("粗色斑抑制")
                value: root.controller.waveletCoarse
                from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 50.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setWaveletCoarse(newValue, interactive) }
            }

            // Chroma Denoise
            ColumnLayout {
                Layout.fillWidth: true
                enabled: !root.controller.ai.active
                opacity: enabled ? 1.0 : 0.6
                spacing: 4
                Text {
                    text: root.controller.trKey("色度降噪")
                    color: Theme.muted
                    font.pixelSize: Theme.captionSize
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
                        delegate: FlatButton {
                            required property var modelData
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            compact: true
                            selected: root.controller.chromaDenoise === modelData.mode
                            text: root.controller.trKey(modelData.label)
                            onClicked: root.controller.setChromaDenoise(modelData.mode)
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
                    color: Theme.muted
                    font.pixelSize: Theme.captionSize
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
                        delegate: FlatButton {
                            required property var modelData
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            compact: true
                            selected: root.controller.rawNoiseReduction === modelData.level
                            text: root.controller.trKey(modelData.label)
                            onClicked: root.controller.setRawNoiseReduction(modelData.level)
                        }
                    }
                }
            }
        }
    }

    // 3. 锐化（后段）
    CollapsibleSection {
        objectName: "creativeSharpeningCard"
        Layout.fillWidth: true
        headerObjectName: "detailSharpeningSectionHeader"
        title: root.controller.trKey("锐化")
        badgeText: root.controller.trKey("后段")
        modified: root.controller.sharpeningModified
        expanded: true
        contentSpacing: 10

        headerTrailing: ToolbarIconButton {
            objectName: "resetSharpeningButton"
            visible: root.controller.sharpeningModified
            implicitWidth: 24
            implicitHeight: 24
            iconKind: "Reset"
            iconSize: 13
            enabled: root.controller.hasPhoto && root.controller.sharpeningModified
            tooltipText: root.controller.trKey("重置锐化")
            onClicked: root.controller.resetSharpening()
        }

        ParameterRow {
            objectName: "sharpeningAmountSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("锐化")
            value: root.controller.sharpening * 100.0
            from: 0.0; to: 200.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(newValue, interactive) { root.controller.setSharpening(newValue / 100.0, interactive) }
        }

        ParameterRow {
            objectName: "sharpenV2RadiusSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("半径")
            value: root.controller.sharpenV2Radius
            from: 0.5; to: 3.0; stepSize: 0.1; defaultValue: 1.0; decimals: 1; unit: "px"
            onValueEdited: function(newValue, interactive) { root.controller.setSharpenV2Radius(newValue, interactive) }
        }

        ParameterRow {
            objectName: "sharpenV2DetailSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("细节")
            value: root.controller.sharpenV2Detail
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 25.0; decimals: 0; unit: "%"
            onValueEdited: function(newValue, interactive) { root.controller.setSharpenV2Detail(newValue, interactive) }
        }

        ParameterRow {
            objectName: "sharpenV2MaskingSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("蒙版")
            value: root.controller.sharpenV2Masking
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "%"
            onValueEdited: function(newValue, interactive) { root.controller.setSharpenV2Masking(newValue, interactive) }
        }

        FlatButton {
            objectName: "sharpenMaskPreviewButton"
            Layout.fillWidth: true
            compact: true
            enabled: root.controller.hasPhoto
            selected: root.controller.sharpenMaskPreviewActive
            iconKind: "Inspection"
            text: root.controller.trKey("蒙版预览")
            onClicked: root.controller.setSharpenMaskPreview(!root.controller.sharpenMaskPreviewActive)
        }
    }
}
