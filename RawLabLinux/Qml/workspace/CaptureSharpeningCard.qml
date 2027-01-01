import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

CollapsibleSection {
    id: root
    objectName: "captureSharpeningCard"

    required property var controller
    property bool fineExpanded: false

    readonly property bool showCard: root.controller.supportsCaptureSharpening
    readonly property bool csIsV4: root.controller.supportsRawFrontEndV4
    readonly property bool csActive: root.showCard && root.csIsV4 && root.controller.captureSharpeningEnabled
    readonly property bool csRadiusAuto: root.controller.captureSharpeningRadiusMode !== "manual"
    readonly property bool csThresholdAuto: root.controller.captureSharpeningThresholdMode !== "manual"
    readonly property real csEffectiveRadius: {
        if (!root.csRadiusAuto) return root.controller.captureSharpeningRadius
        const rep = root.controller.captureSharpeningReport
        if (rep && rep.valid && Number(rep.appliedSigma) > 0.05) {
            return Number(rep.appliedSigma)
        }
        return root.controller.captureSharpeningRadius
    }

    visible: root.showCard
    showTopDivider: false
    headerObjectName: "detailCaptureSharpeningSectionHeader"
    title: root.controller.trKey("捕获锐化")
    badgeText: root.controller.trKey("RAW 前端")
    modified: root.controller.captureSharpeningModified
    expanded: true
    contentSpacing: 8

    headerTrailing: RowLayout {
        spacing: 4
        ToolbarIconButton {
            objectName: "resetCaptureSharpeningButton"
            visible: root.controller.captureSharpeningModified
            implicitWidth: 24
            implicitHeight: 24
            iconKind: "Reset"
            iconSize: 13
            enabled: root.controller.hasPhoto && root.controller.captureSharpeningModified
            tooltipText: root.controller.trKey("重置捕获锐化")
            onClicked: root.controller.resetCaptureSharpening()
        }
        DarkSwitch {
            objectName: "captureSharpeningSwitch"
            checkedState: root.csIsV4 && root.controller.captureSharpeningEnabled
            enabled: root.controller.hasPhoto && root.csIsV4
            onToggled: root.controller.setCaptureSharpeningEnabled(checked)
        }
    }

    Text {
        Layout.fillWidth: true
        Layout.preferredWidth: 0
        text: root.controller.trKey("在去马赛克阶段补偿传感器光学低通与衍射模糊")
        color: Theme.subtle
        font.pixelSize: Theme.captionSize
        wrapMode: Text.WordWrap
    }

    Rectangle {
        objectName: "csAiNotice"
        visible: root.controller.ai.active
        Layout.fillWidth: true
        implicitHeight: csAiNoticeText.implicitHeight + 12
        radius: Theme.radiusSmall
        color: Theme.selectedSurface
        Text {
            id: csAiNoticeText
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.margins: 8
            text: root.controller.trKey("AI 降噪开启时已自动停用捕获锐化")
            color: Theme.accent
            font.pixelSize: Theme.captionSize
            wrapMode: Text.Wrap
        }
    }

    // Non-v4 upgrade banner
    Rectangle {
        objectName: "csNonV4Banner"
        visible: !root.csIsV4
        Layout.fillWidth: true
        implicitHeight: nonV4Row.implicitHeight + 12
        radius: Theme.radiusSmall
        color: Theme.selectedSurface

        RowLayout {
            id: nonV4Row
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 6
            spacing: 6

            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("捕获锐化需要处理版本 v4")
                color: Theme.foreground
                font.pixelSize: Theme.captionSize
                wrapMode: Text.WordWrap
            }

            FlatButton {
                objectName: "upgradeToV4Button"
                compact: true
                selected: true
                implicitHeight: 24
                text: root.controller.trKey("切换到处理 v4")
                onClicked: root.controller.upgradeToV4ForCaptureSharpening()
            }
        }
    }

    // Zoom < 1:1 inspection hint banner
    Rectangle {
        objectName: "csZoomHintBanner"
        visible: root.csActive && root.controller.actualZoomRatio < 0.99
        Layout.fillWidth: true
        implicitHeight: zoomHintRow.implicitHeight + 12
        radius: Theme.radiusSmall
        color: Theme.inputSurface

        RowLayout {
            id: zoomHintRow
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 6
            spacing: 6

            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("建议在 1:1 视图下观察捕获锐化细节")
                color: Theme.muted
                font.pixelSize: Theme.captionSize
                wrapMode: Text.WordWrap
            }

            FlatButton {
                objectName: "zoomToActualButton"
                compact: true
                selected: true
                implicitHeight: 24
                text: root.controller.trKey("放大至 1:1")
                onClicked: root.controller.setActualSize()
            }
        }
    }

    ColumnLayout {
        Layout.fillWidth: true
        visible: root.csActive
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("自动半径")
                color: Theme.foreground
                font.pixelSize: Theme.bodySize
                elide: Text.ElideRight
            }

            DarkSwitch {
                objectName: "csAutoRadiusSwitch"
                checkedState: root.csRadiusAuto
                onToggled: root.controller.setCaptureSharpeningRadiusMode(checked ? "auto" : "manual")
            }
        }

        Rectangle {
            objectName: "csAutoReportPill"
            visible: root.controller.captureSharpeningAutoCaption.length > 0
            Layout.fillWidth: true
            implicitHeight: csReportText.contentHeight + 10
            radius: Theme.radiusSmall
            color: Theme.inputSurface

            Text {
                id: csReportText
                objectName: "csAutoCaptionText"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 5
                text: root.controller.captureSharpeningAutoCaption
                color: Theme.accent
                font.family: "monospace"
                font.pixelSize: Theme.captionSize
                wrapMode: Text.WordWrap
            }
        }

        ParameterRow {
            objectName: "csRadiusSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("半径")
            value: root.csEffectiveRadius
            from: 0.40; to: 1.50; stepSize: 0.02; defaultValue: 0.80; decimals: 2; unit: "px"
            onValueEdited: function(newValue, interactive) { root.controller.setCaptureSharpeningRadius(newValue, interactive) }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("自动噪点保护")
                color: Theme.foreground
                font.pixelSize: Theme.bodySize
                elide: Text.ElideRight
            }

            DarkSwitch {
                objectName: "csAutoThresholdSwitch"
                checkedState: root.csThresholdAuto
                onToggled: root.controller.setCaptureSharpeningThresholdMode(checked ? "auto" : "manual")
            }
        }

        ParameterRow {
            objectName: "csThresholdSliderRow"
            Layout.fillWidth: true
            visible: !root.csThresholdAuto
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("噪点阈值")
            value: root.controller.captureSharpeningThreshold
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 50.0; decimals: 0; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setCaptureSharpeningThreshold(newValue, interactive) }
        }

        FlatButton {
            objectName: "csMaskPreviewButton"
            Layout.fillWidth: true
            compact: true
            selected: root.controller.captureSharpeningMaskPreviewActive
            iconKind: "Inspection"
            text: root.controller.trKey("锐化蒙版预览")
            onClicked: root.controller.setCaptureSharpeningMaskPreview(!root.controller.captureSharpeningMaskPreviewActive)
        }

        Text {
            objectName: "csMaskLegendText"
            visible: root.controller.captureSharpeningMaskPreviewActive
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            text: root.controller.trKey("白色：锐化区域 · 黑色：噪点保护 · 红色：高光裁剪保护")
            color: Theme.muted
            font.pixelSize: Theme.captionSize
            wrapMode: Text.WordWrap
        }

        // Collapsible Fine Adjustments
        Button {
            objectName: "csFineToggleButton"
            Layout.fillWidth: true
            implicitHeight: 24
            padding: 0
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            onClicked: root.fineExpanded = !root.fineExpanded
            contentItem: RowLayout {
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 10
                    Layout.preferredHeight: 10
                    kind: "ChevronDown"
                    rotation: root.fineExpanded ? 0 : -90
                    color: Theme.muted
                }
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("精细调整")
                    color: Theme.foreground
                    font.pixelSize: Theme.captionSize
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                Rectangle {
                    visible: root.controller.captureSharpeningFineModified
                    Layout.preferredWidth: 4
                    Layout.preferredHeight: 4
                    radius: 2
                    color: Theme.accent
                }
            }
            background: Rectangle {
                radius: Theme.radiusSmall
                color: parent.hovered ? Theme.hoverSurface : "transparent"
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: root.fineExpanded
            spacing: 8

            ParameterRow {
                objectName: "csIterationsSliderRow"
                Layout.fillWidth: true
                label: root.controller.trKey("迭代次数")
                value: root.controller.captureSharpeningIterations
                from: 1.0; to: 10.0; stepSize: 1.0; defaultValue: 3.0; decimals: 0; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setCaptureSharpeningIterations(Math.round(newValue), interactive) }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("抗振铃保护")
                    color: Theme.foreground
                    font.pixelSize: Theme.bodySize
                    elide: Text.ElideRight
                }
                DarkSwitch {
                    objectName: "csAntiRingingSwitch"
                    checkedState: root.controller.captureSharpeningAntiRinging
                    onToggled: root.controller.setCaptureSharpeningAntiRinging(checked)
                }
            }

            ParameterRow {
                objectName: "csCornerBoostSliderRow"
                Layout.fillWidth: true
                label: root.controller.trKey("边角增强")
                value: root.controller.captureSharpeningCornerBoost
                from: 0.0; to: 0.5; stepSize: 0.02; defaultValue: 0.0; decimals: 2; unit: ""
                onValueEdited: function(newValue, interactive) { root.controller.setCaptureSharpeningCornerBoost(newValue, interactive) }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("新 RAW 默认行为")
                    color: Theme.subtle
                    font.pixelSize: Theme.captionSize
                    elide: Text.ElideRight
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 4
                    readonly property var defs: root.controller.captureSharpeningDefaults
                    readonly property bool defEnabled: Boolean(defs && defs.enabled)
                    readonly property string defMode: (defs && defs.radiusMode) ? defs.radiusMode : "auto"
                    readonly property real defRadius: (defs && defs.radiusPx) ? Number(defs.radiusPx) : 0.80

                    Repeater {
                        model: [
                            { id: "auto", label: "自动", enabled: true, mode: "auto" },
                            { id: "fixed", label: "手动", enabled: true, mode: "fixed" },
                            { id: "off", label: "停用", enabled: false, mode: "auto" }
                        ]
                        delegate: FlatButton {
                            required property var modelData
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            compact: true
                            selected: modelData.enabled
                                ? (parent.defEnabled && parent.defMode === modelData.mode)
                                : !parent.defEnabled
                            text: root.controller.trKey(modelData.label)
                            onClicked: root.controller.setCaptureSharpeningDefaults(modelData.enabled, modelData.mode, parent.defRadius)
                        }
                    }
                }
            }
        }
    }
}
