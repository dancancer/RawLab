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

    spacing: 12

    readonly property var report: root.controller.lensReport
    readonly property var lensState: root.controller.lensCorrectionState
    readonly property bool rawOpticsSupported: Boolean(report.supported)

    // 3. Lensfun Profile Correction Card (RAW only)
    Rectangle {
        objectName: "lensCorrectionCard"
        Layout.fillWidth: true
        implicitHeight: lensCol.implicitHeight + 20
        radius: 6
        color: "#212124"
        border.width: 1
        border.color: root.controller.lensCorrectionModified ? "#55f2ce48" : "#36363b"

        ColumnLayout {
            id: lensCol
            anchors.fill: parent
            anchors.margins: 10
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    kind: "Lens"
                    color: root.controller.lensCorrectionModified ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("镜头校正")
                    color: root.controller.lensCorrectionModified ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                ToolbarIconButton {
                    objectName: "resetLensCorrectionButton"
                    implicitWidth: 22
                    implicitHeight: 22
                    iconKind: "Reset"
                    iconSize: 13
                    enabled: root.rawOpticsSupported && root.controller.lensCorrectionModified
                    tooltipText: root.controller.trKey("重置镜头校正")
                    onClicked: root.controller.resetLensProfileCorrection()
                }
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
                    delegate: Button {
                        id: modeBtn
                        objectName: modelData.manual ? "lensModeManualButton" : "lensModeAutoButton"
                        required property var modelData
                        readonly property bool selected: Boolean(root.lensState.manual) === modelData.manual
                        Layout.fillWidth: true
                        implicitHeight: 24
                        enabled: root.rawOpticsSupported
                        focusPolicy: Qt.NoFocus
                        onClicked: root.controller.setLensProfileMode(modelData.manual)

                        contentItem: Text {
                            text: root.controller.trKey(modeBtn.modelData.labelKey)
                            color: modeBtn.selected ? "#252110" : "#eeeef2"
                            font.pixelSize: 10
                            font.weight: modeBtn.selected ? Font.DemiBold : Font.Medium
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 4
                            color: modeBtn.selected ? "#f2ce48" : (modeBtn.hovered ? "#3a3c43" : "#1c1c1f")
                            border.width: 1
                            border.color: modeBtn.selected ? "#f2ce48" : "#444449"
                        }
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
                color: "#b1b1bc"
                font.pixelSize: 10
                elide: Text.ElideRight
            }

            // Selected lens profile selector button (opens searchable popup)
            Button {
                id: profilePickerBtn
                objectName: "lensProfilePickerButton"
                Layout.fillWidth: true
                visible: root.rawOpticsSupported
                implicitHeight: 28
                leftPadding: 8
                rightPadding: 8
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
                        color: Boolean(root.lensState.manual) ? "#f2ce48" : "#eeeef2"
                        font.pixelSize: 11
                        elide: Text.ElideRight
                        verticalAlignment: Text.AlignVCenter
                    }
                    EditorIcon {
                        Layout.preferredWidth: 11
                        Layout.preferredHeight: 11
                        kind: "ChevronDown"
                        color: "#b1b1bc"
                    }
                }
                background: Rectangle {
                    radius: 4
                    color: profilePickerBtn.hovered ? "#34363d" : "#1a1a1d"
                    border.width: 1
                    border.color: lensPickerPopup.opened ? "#f2ce48" : "#3d3d43"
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
                        color: Boolean(root.report.canEnableDistortion) ? "#eeeef2" : "#787882"
                        font.pixelSize: 11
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
                        color: Boolean(root.report.canEnableTca) ? "#eeeef2" : "#787882"
                        font.pixelSize: 11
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
                        color: Boolean(root.report.canEnableVignetting) ? "#eeeef2" : "#787882"
                        font.pixelSize: 11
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
                        color: "#eeeef2"
                        font.pixelSize: 11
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

            // Status message + crop scale readout (also displays Raster unsupported note)
            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    objectName: "lensStatusMessageLabel"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: String(root.report.statusMessage || "")
                    color: root.rawOpticsSupported ? "#b1b1bc" : "#9a9aa6"
                    font.pixelSize: 10
                    wrapMode: Text.WordWrap
                }
                Text {
                    objectName: "lensCropScaleLabel"
                    visible: root.rawOpticsSupported && String(root.report.cropScaleText || "").length > 0
                    text: String(root.report.cropScaleText || "")
                    color: "#f2ce48"
                    font.family: "monospace"
                    font.pixelSize: 10
                }
            }
        }
    }

    // 4. Defringe Card (Purple & Green — enabled on BOTH RAW & Raster)
    Rectangle {
        objectName: "defringeCard"
        Layout.fillWidth: true
        implicitHeight: defringeCol.implicitHeight + 20
        radius: 6
        color: "#212124"
        border.width: 1
        border.color: root.controller.defringeModified ? "#55f2ce48" : "#36363b"

        ColumnLayout {
            id: defringeCol
            anchors.fill: parent
            anchors.margins: 10
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    kind: "Lens"
                    color: root.controller.defringeModified ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("去边")
                    color: root.controller.defringeModified ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                ToolbarIconButton {
                    objectName: "resetDefringeButton"
                    implicitWidth: 22
                    implicitHeight: 22
                    iconKind: "Reset"
                    iconSize: 13
                    enabled: root.controller.hasPhoto && root.controller.defringeModified
                    tooltipText: root.controller.trKey("重置去边")
                    onClicked: root.controller.resetDefringe()
                }
            }

            ParameterRow {
                objectName: "defringePurpleAmountSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("紫边数量")
                value: Number(root.lensState.defringePurpleAmount || 0.0)
                from: 0.0
                to: 20.0
                stepSize: 0.5
                defaultValue: 0.0
                decimals: 1
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setDefringePurpleAmount(newValue, interactive)
                }
            }

            ParameterRow {
                objectName: "defringePurpleHueSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("紫边色相")
                value: root.lensState.defringePurpleHue !== undefined ? Number(root.lensState.defringePurpleHue) : 50.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setDefringePurpleHue(newValue, interactive)
                }
            }

            ParameterRow {
                objectName: "defringeGreenAmountSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("绿边数量")
                value: Number(root.lensState.defringeGreenAmount || 0.0)
                from: 0.0
                to: 20.0
                stepSize: 0.5
                defaultValue: 0.0
                decimals: 1
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setDefringeGreenAmount(newValue, interactive)
                }
            }

            ParameterRow {
                objectName: "defringeGreenHueSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("绿边色相")
                value: root.lensState.defringeGreenHue !== undefined ? Number(root.lensState.defringeGreenHue) : 50.0
                from: 0.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setDefringeGreenHue(newValue, interactive)
                }
            }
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
            color: "#292c32"
            border.width: 1
            border.color: "#444449"
            radius: 6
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
                    color: "#eeeef2"
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                ToolbarIconButton {
                    implicitWidth: 22
                    implicitHeight: 22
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
                implicitHeight: 28
                text: root.lensSearchQuery
                placeholderText: root.controller.trKey("搜索镜头")
                placeholderTextColor: "#787882"
                color: "#eeeef2"
                font.pixelSize: 11
                leftPadding: 8
                rightPadding: 8
                onTextChanged: root.lensSearchQuery = text
                background: Rectangle {
                    radius: 4
                    color: "#1b1c20"
                    border.width: 1
                    border.color: lensSearchField.activeFocus ? "#f2ce48" : "#444449"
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
                                color: candBtn.isSelected ? "#f2ce48" : "#eeeef2"
                                font.pixelSize: 11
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
                                    color: "#9a9aa6"
                                    font.pixelSize: 9
                                    elide: Text.ElideRight
                                }
                            }
                        }

                        background: Rectangle {
                            radius: 4
                            color: candBtn.isSelected ? "#24f2ce48" : (candBtn.hovered ? "#3a3c43" : "#1e1f24")
                            border.width: 1
                            border.color: candBtn.isSelected ? "#f2ce48" : "#34363d"
                        }
                    }
                }

                Text {
                    anchors.centerIn: parent
                    visible: lensPickerPopup.candidates.length === 0
                    text: root.controller.trKey("未找到镜头")
                    color: "#9a9aa6"
                    font.pixelSize: 11
                }
            }
        }
    }
}
