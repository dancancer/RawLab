import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "captureSharpeningCard"

    required property var controller
    property bool fineExpanded: false

    readonly property bool showCard: root.controller.supportsCaptureSharpening
    readonly property bool csIsV4: root.controller.processingVersion === 4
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
    clip: true
    implicitHeight: csCol.implicitHeight + 20
    radius: 6
    color: "#212124"
    border.width: 1
    border.color: root.controller.captureSharpeningModified ? "#55f2ce48" : "#36363b"

    ColumnLayout {
        id: csCol
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 10
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 5

            EditorIcon {
                Layout.preferredWidth: 14
                Layout.preferredHeight: 14
                kind: "Sharpening"
                color: root.csActive ? "#f2ce48" : "#b1b1bc"
            }

            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("捕获锐化")
                color: root.csActive ? "#f2ce48" : "#eeeef2"
                font.pixelSize: 12
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }

            Rectangle {
                implicitWidth: csBadgeText.implicitWidth + 8
                implicitHeight: 16
                radius: 3
                color: "#21f2ce48"
                Text {
                    id: csBadgeText
                    anchors.centerIn: parent
                    text: root.controller.trKey("RAW 前端")
                    color: "#f2ce48"
                    font.pixelSize: 9
                    font.weight: Font.DemiBold
                }
            }

            ToolbarIconButton {
                objectName: "resetCaptureSharpeningButton"
                implicitWidth: 22
                implicitHeight: 22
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
            color: "#848490"
            font.pixelSize: 10
            wrapMode: Text.WordWrap
        }

        Rectangle {
            objectName: "csAiNotice"
            visible: root.controller.ai.active
            Layout.fillWidth: true
            implicitHeight: csAiNoticeText.implicitHeight + 12
            radius: 4
            color: "#2c2820"
            border.width: 1
            border.color: "#66f2ce48"
            Text {
                id: csAiNoticeText
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.margins: 8
                text: root.controller.trKey("AI 降噪开启时已自动停用捕获锐化")
                color: "#d8c98a"
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }
        }

        // Non-v4 upgrade banner
        Rectangle {
            objectName: "csNonV4Banner"
            visible: !root.csIsV4
            Layout.fillWidth: true
            implicitHeight: nonV4Row.implicitHeight + 12
            radius: 4
            color: "#2c2820"
            border.width: 1
            border.color: "#66f2ce48"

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
                    color: "#eeeef2"
                    font.pixelSize: 10
                    wrapMode: Text.WordWrap
                }

                Button {
                    objectName: "upgradeToV4Button"
                    implicitHeight: 22
                    leftPadding: 7
                    rightPadding: 7
                    focusPolicy: Qt.NoFocus
                    onClicked: root.controller.upgradeToV4ForCaptureSharpening()
                    contentItem: Text {
                        text: root.controller.trKey("切换到处理 v4")
                        color: "#252110"
                        font.pixelSize: 10
                        font.weight: Font.DemiBold
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: "#f2ce48"
                    }
                }
            }
        }

        // Zoom < 1:1 inspection hint banner
        Rectangle {
            objectName: "csZoomHintBanner"
            visible: root.csActive && root.controller.actualZoomRatio < 0.99
            Layout.fillWidth: true
            implicitHeight: zoomHintRow.implicitHeight + 12
            radius: 4
            color: "#26282e"
            border.width: 1
            border.color: "#444449"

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
                    color: "#b1b1bc"
                    font.pixelSize: 10
                    wrapMode: Text.WordWrap
                }

                Button {
                    objectName: "zoomToActualButton"
                    implicitHeight: 22
                    leftPadding: 7
                    rightPadding: 7
                    focusPolicy: Qt.NoFocus
                    onClicked: root.controller.setActualSize()
                    contentItem: Text {
                        text: root.controller.trKey("放大至 1:1")
                        color: "#f2ce48"
                        font.pixelSize: 10
                        font.weight: Font.Medium
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.hovered ? "#3a3c43" : "#1f2024"
                        border.width: 1
                        border.color: "#55f2ce48"
                    }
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
                    color: "#eeeef2"
                    font.pixelSize: 11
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
                radius: 4
                color: "#1b1d22"
                border.width: 1
                border.color: "#363840"

                Text {
                    id: csReportText
                    objectName: "csAutoCaptionText"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 5
                    text: root.controller.captureSharpeningAutoCaption
                    color: "#f2ce48"
                    font.family: "monospace"
                    font.pixelSize: 10
                    wrapMode: Text.WordWrap
                }
            }

            ParameterRow {
                objectName: "csRadiusSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "Sharpening"
                label: root.controller.trKey("半径")
                value: root.csEffectiveRadius
                from: 0.40
                to: 1.50
                stepSize: 0.02
                defaultValue: 0.80
                decimals: 2
                unit: "px"
                onValueEdited: function(newValue, interactive) {
                    root.controller.setCaptureSharpeningRadius(newValue, interactive)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("自动噪点保护")
                    color: "#eeeef2"
                    font.pixelSize: 11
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
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setCaptureSharpeningThreshold(newValue, interactive)
                }
            }

            Button {
                objectName: "csMaskPreviewButton"
                Layout.fillWidth: true
                implicitHeight: 26
                focusPolicy: Qt.NoFocus
                readonly property bool active: root.controller.captureSharpeningMaskPreviewActive
                onClicked: root.controller.setCaptureSharpeningMaskPreview(!active)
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
                        text: root.controller.trKey("锐化蒙版预览")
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

            Text {
                objectName: "csMaskLegendText"
                visible: root.controller.captureSharpeningMaskPreviewActive
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("白色：锐化区域 · 黑色：噪点保护 · 红色：高光裁剪保护")
                color: "#b1b1bc"
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            // Collapsible Fine Adjustments
            Button {
                objectName: "csFineToggleButton"
                Layout.fillWidth: true
                implicitHeight: 22
                padding: 0
                focusPolicy: Qt.NoFocus
                onClicked: root.fineExpanded = !root.fineExpanded
                contentItem: RowLayout {
                    spacing: 4
                    Text {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        text: root.controller.trKey("精细调整")
                        color: root.controller.captureSharpeningFineModified ? "#f2ce48" : "#b1b1bc"
                        font.pixelSize: 11
                        font.weight: Font.Medium
                        elide: Text.ElideRight
                    }
                    EditorIcon {
                        Layout.preferredWidth: 11
                        Layout.preferredHeight: 11
                        kind: "ChevronDown"
                        rotation: root.fineExpanded ? 0 : -90
                        color: "#b1b1bc"
                    }
                }
                background: Rectangle { color: "transparent" }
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
                    from: 1.0
                    to: 10.0
                    stepSize: 1.0
                    defaultValue: 3.0
                    decimals: 0
                    unit: ""
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setCaptureSharpeningIterations(Math.round(newValue), interactive)
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    Text {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        text: root.controller.trKey("抗振铃保护")
                        color: "#eeeef2"
                        font.pixelSize: 11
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
                    from: 0.0
                    to: 0.5
                    stepSize: 0.02
                    defaultValue: 0.0
                    decimals: 2
                    unit: ""
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setCaptureSharpeningCornerBoost(newValue, interactive)
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 4
                    Text {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        text: root.controller.trKey("新 RAW 默认行为")
                        color: "#848490"
                        font.pixelSize: 10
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
                            delegate: Button {
                                required property var modelData
                                readonly property bool selected: modelData.enabled
                                    ? (parent.defEnabled && parent.defMode === modelData.mode)
                                    : !parent.defEnabled
                                Layout.fillWidth: true
                                implicitHeight: 22
                                focusPolicy: Qt.NoFocus
                                onClicked: root.controller.setCaptureSharpeningDefaults(modelData.enabled, modelData.mode, parent.defRadius)
                                contentItem: Text {
                                    text: root.controller.trKey(modelData.label)
                                    color: parent.selected ? "#252110" : "#eeeef2"
                                    font.pixelSize: 10
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                                background: Rectangle {
                                    radius: 4
                                    color: parent.selected ? "#f2ce48" : "#1c1c1f"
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
}
