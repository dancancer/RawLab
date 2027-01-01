import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "opticsCardRoot"

    required property var controller
    readonly property bool lensPickerOpen: lensPickerPopup.opened
    readonly property bool takeoverLocked: root.controller && root.controller.agent && root.controller.agent.takeoverLocked
    onTakeoverLockedChanged: if (takeoverLocked && lensPickerPopup.opened) lensPickerPopup.close()
    property string lensSearchQuery: ""

    signal popupClosed()

    spacing: 0

    readonly property var report: root.controller.lensReport
    readonly property var lensState: root.controller.lensCorrectionState
    readonly property bool rawOpticsSupported: Boolean(report.supported)

    // 3. 镜头校正（RAW only）
    CollapsibleSection {
        objectName: "lensCorrectionCard"
        Layout.fillWidth: true
        headerObjectName: "geometryLensSectionHeader"
        title: root.controller.trKey("镜头校正")
        modified: root.controller.lensCorrectionModified
        expanded: true
        contentSpacing: 8

        headerTrailing: ToolbarIconButton {
            objectName: "resetLensCorrectionButton"
            visible: root.controller.lensCorrectionModified
            implicitWidth: 24
            implicitHeight: 24
            iconKind: "Reset"
            iconSize: 13
            enabled: root.rawOpticsSupported && root.controller.lensCorrectionModified
            tooltipText: root.controller.trKey("重置镜头校正")
            onClicked: root.controller.resetLensProfileCorrection()
        }

        // Automatic / Manual mode selector
        RowLayout {
            Layout.fillWidth: true
            visible: root.rawOpticsSupported
            spacing: 4

            Repeater {
                model: [
                    { manual: false, labelKey: "自动" },
                    { manual: true, labelKey: "手动" }
                ]
                delegate: FlatButton {
                    objectName: modelData.manual ? "lensModeManualButton" : "lensModeAutoButton"
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    compact: true
                    enabled: root.rawOpticsSupported
                    selected: Boolean(root.lensState.manual) === modelData.manual
                    text: root.controller.trKey(modelData.labelKey)
                    onClicked: root.controller.setLensProfileMode(modelData.manual)
                }
            }
        }

        // Detected camera + lens + focal readout
        Text {
            objectName: "detectedLensMetadataLabel"
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            visible: root.rawOpticsSupported && String(root.report.detectedLensText || "").length > 0
            text: String(root.report.detectedLensText || "")
            color: Theme.muted
            font.pixelSize: Theme.captionSize
            elide: Text.ElideRight
        }

        // Selected lens profile selector button (opens searchable popup)
        Button {
            id: profilePickerBtn
            objectName: "lensProfilePickerButton"
            Layout.fillWidth: true
            visible: root.rawOpticsSupported
            implicitHeight: Theme.controlHeight
            leftPadding: 9
            rightPadding: 9
            hoverEnabled: true
            enabled: root.rawOpticsSupported && Number(root.report.candidateCount || 0) > 0
            focusPolicy: Qt.NoFocus
            onClicked: {
                root.lensSearchQuery = ""
                lensPickerPopup.open()
            }

            contentItem: RowLayout {
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: String(root.report.selectedProfileTitle || root.controller.trKey("未匹配镜头"))
                    color: Boolean(root.lensState.manual) ? Theme.accent : Theme.foreground
                    font.pixelSize: Theme.captionSize
                    elide: Text.ElideRight
                    verticalAlignment: Text.AlignVCenter
                }
                EditorIcon {
                    Layout.preferredWidth: 11
                    Layout.preferredHeight: 11
                    kind: "ChevronDown"
                    color: Theme.muted
                }
            }
            background: Rectangle {
                radius: Theme.radiusControl
                color: profilePickerBtn.hovered ? Theme.hoverSurface : Theme.inputSurface
                border.width: lensPickerPopup.opened ? 1 : 0
                border.color: lensPickerPopup.opened ? Theme.accent : "transparent"
            }
        }

        // 4 Lensfun Switches (Distortion / TCA / Vignetting / Auto-Crop)
        ColumnLayout {
            Layout.fillWidth: true
            visible: root.rawOpticsSupported
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("畸变矫正")
                    color: Boolean(root.report.canEnableDistortion) ? Theme.foreground : Theme.disabledText
                    font.pixelSize: Theme.bodySize
                    elide: Text.ElideRight
                }
                DarkSwitch {
                    objectName: "lensDistortionSwitch"
                    checkedState: Boolean(root.lensState.distortion)
                    enabled: root.rawOpticsSupported && Boolean(root.report.canEnableDistortion)
                    onToggled: root.controller.setLensDistortion(checked)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("横向色差")
                    color: Boolean(root.report.canEnableTca) ? Theme.foreground : Theme.disabledText
                    font.pixelSize: Theme.bodySize
                    elide: Text.ElideRight
                }
                DarkSwitch {
                    objectName: "lensTcaSwitch"
                    checkedState: Boolean(root.lensState.tca)
                    enabled: root.rawOpticsSupported && Boolean(root.report.canEnableTca)
                    onToggled: root.controller.setLensTca(checked)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("暗角校正")
                    color: Boolean(root.report.canEnableVignetting) ? Theme.foreground : Theme.disabledText
                    font.pixelSize: Theme.bodySize
                    elide: Text.ElideRight
                }
                DarkSwitch {
                    objectName: "lensVignettingSwitch"
                    checkedState: Boolean(root.lensState.vignetting)
                    enabled: root.rawOpticsSupported && Boolean(root.report.canEnableVignetting)
                    onToggled: root.controller.setLensVignetting(checked)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("自动裁边")
                    color: Theme.foreground
                    font.pixelSize: Theme.bodySize
                    elide: Text.ElideRight
                }
                DarkSwitch {
                    objectName: "lensAutoCropSwitch"
                    checkedState: root.lensState.autoCrop !== undefined ? Boolean(root.lensState.autoCrop) : true
                    enabled: root.rawOpticsSupported
                    onToggled: root.controller.setLensAutoCrop(checked)
                }
            }
        }

        // Status message + crop scale readout
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Text {
                objectName: "lensStatusMessageLabel"
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: String(root.report.statusMessage || "")
                color: Theme.muted
                font.pixelSize: Theme.captionSize
                wrapMode: Text.WordWrap
            }
            Text {
                objectName: "lensCropScaleLabel"
                visible: root.rawOpticsSupported && String(root.report.cropScaleText || "").length > 0
                text: String(root.report.cropScaleText || "")
                color: Theme.accent
                font.family: "monospace"
                font.pixelSize: Theme.captionSize
            }
        }
    }

    // 4. 去边
    CollapsibleSection {
        objectName: "defringeCard"
        Layout.fillWidth: true
        headerObjectName: "geometryDefringeSectionHeader"
        title: root.controller.trKey("去边")
        modified: root.controller.defringeModified
        expanded: true
        contentSpacing: 10

        headerTrailing: ToolbarIconButton {
            objectName: "resetDefringeButton"
            visible: root.controller.defringeModified
            implicitWidth: 24
            implicitHeight: 24
            iconKind: "Reset"
            iconSize: 13
            enabled: root.controller.hasPhoto && root.controller.defringeModified
            tooltipText: root.controller.trKey("重置去边")
            onClicked: root.controller.resetDefringe()
        }

        ParameterRow {
            objectName: "defringePurpleAmountSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("紫边数量")
            value: Number(root.lensState.defringePurpleAmount || 0.0)
            from: 0.0; to: 20.0; stepSize: 0.5; defaultValue: 0.0; decimals: 1; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setDefringePurpleAmount(newValue, interactive) }
        }

        ParameterRow {
            objectName: "defringePurpleHueSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("紫边色相")
            value: root.lensState.defringePurpleHue !== undefined ? Number(root.lensState.defringePurpleHue) : 50.0
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 50.0; decimals: 0; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setDefringePurpleHue(newValue, interactive) }
        }

        ParameterRow {
            objectName: "defringeGreenAmountSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("绿边数量")
            value: Number(root.lensState.defringeGreenAmount || 0.0)
            from: 0.0; to: 20.0; stepSize: 0.5; defaultValue: 0.0; decimals: 1; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setDefringeGreenAmount(newValue, interactive) }
        }

        ParameterRow {
            objectName: "defringeGreenHueSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("绿边色相")
            value: root.lensState.defringeGreenHue !== undefined ? Number(root.lensState.defringeGreenHue) : 50.0
            from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 50.0; decimals: 0; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setDefringeGreenHue(newValue, interactive) }
        }
    }

    // Searchable Lensfun Profile Picker Popup
    Popup {
        id: lensPickerPopup
        objectName: "lensProfilePickerPopup"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: 340
        height: 360
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        padding: 12
        onOpened: lensSearchField.forceActiveFocus()
        onClosed: root.popupClosed()

        background: Rectangle {
            color: Theme.popupSurface
            border.width: 1
            border.color: Theme.outline
            radius: Theme.radiusPopup
        }

        readonly property var candidates: lensPickerPopup.opened
            ? root.controller.filteredLensCandidates(root.lensSearchQuery)
            : []

        contentItem: ColumnLayout {
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("选择镜头")
                    color: Theme.foreground
                    font.pixelSize: Theme.bodySize
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                ToolbarIconButton {
                    implicitWidth: 24
                    implicitHeight: 24
                    iconKind: "Dismiss"
                    iconSize: 12
                    tooltipText: root.controller.trKey("关闭镜头选择")
                    onClicked: lensPickerPopup.close()
                }
            }

            TextField {
                id: lensSearchField
                objectName: "lensSearchField"
                Layout.fillWidth: true
                implicitHeight: Theme.controlHeight
                text: root.lensSearchQuery
                placeholderText: root.controller.trKey("搜索镜头")
                placeholderTextColor: Theme.subtle
                color: Theme.foreground
                font.pixelSize: Theme.captionSize
                leftPadding: 8
                rightPadding: 8
                onTextChanged: root.lensSearchQuery = text
                background: Rectangle {
                    radius: Theme.radiusControl
                    color: Theme.inputSurface
                    border.width: lensSearchField.activeFocus ? 1 : 0
                    border.color: lensSearchField.activeFocus ? Theme.accent : "transparent"
                }
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                ListView {
                    id: lensListView
                    objectName: "lensCandidateListView"
                    anchors.fill: parent
                    clip: true
                    spacing: 4
                    model: lensPickerPopup.candidates

                    delegate: Button {
                        id: candBtn
                        required property var modelData
                        readonly property bool isSelected:
                            Boolean(root.lensState.manual) && String(root.lensState.profileId || "") === String(modelData.id || "")
                        width: lensListView.width
                        implicitHeight: 40
                        leftPadding: 8
                        rightPadding: 8
                        hoverEnabled: true
                        focusPolicy: Qt.NoFocus
                        onClicked: {
                            root.controller.selectLensProfile(String(modelData.id || ""))
                            lensPickerPopup.close()
                        }

                        contentItem: ColumnLayout {
                            spacing: 2
                            Text {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 0
                                text: String(candBtn.modelData.title || "")
                                color: candBtn.isSelected ? Theme.accent : Theme.foreground
                                font.pixelSize: Theme.captionSize
                                font.weight: candBtn.isSelected ? Font.DemiBold : Font.Normal
                                elide: Text.ElideRight
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6
                                Text {
                                    Layout.fillWidth: true
                                    Layout.preferredWidth: 0
                                    text: {
                                        var tags = []
                                        if (candBtn.modelData.hasDistortion) tags.push(root.controller.trKey("畸变"))
                                        if (candBtn.modelData.hasTca) tags.push(root.controller.trKey("横向色差"))
                                        if (candBtn.modelData.hasVignetting) tags.push(root.controller.trKey("暗角校正"))
                                        return tags.join(" · ")
                                    }
                                    color: Theme.muted
                                    font.pixelSize: Theme.smallSize
                                    elide: Text.ElideRight
                                }
                            }
                        }

                        background: Rectangle {
                            radius: Theme.radiusControl
                            color: candBtn.isSelected ? Theme.selectedSurface : (candBtn.hovered ? Theme.hoverSurface : Theme.raisedSurface)
                        }
                    }
                }

                Text {
                    anchors.centerIn: parent
                    visible: lensPickerPopup.candidates.length === 0
                    text: root.controller.trKey("未找到镜头")
                    color: Theme.muted
                    font.pixelSize: Theme.captionSize
                }
            }
        }
    }
}
