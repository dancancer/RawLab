import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "geometryPanel"

    required property var controller
    readonly property bool lensPickerOpen: opticsCard.lensPickerOpen
    property bool positionExpanded: false

    signal popupClosed()

    spacing: 12

    readonly property var aspectPresets: [
        { id: 0, labelKey: "自由", rawLabel: false },
        { id: 1, labelKey: "原始比例", rawLabel: false },
        { id: 2, labelKey: "1:1", rawLabel: true },
        { id: 3, labelKey: "3:2", rawLabel: true },
        { id: 4, labelKey: "4:3", rawLabel: true },
        { id: 5, labelKey: "16:9", rawLabel: true }
    ]

    readonly property var gridModes: [
        { id: 1, labelKey: "三分网格" },
        { id: 2, labelKey: "黄金比例" },
        { id: 0, labelKey: "无网格" }
    ]

    // 1. Crop & Straighten Card
    Rectangle {
        objectName: "cropStraightenCard"
        Layout.fillWidth: true
        implicitHeight: cropCol.implicitHeight + 20
        radius: 6
        color: "#212124"
        border.width: 1
        border.color: (root.controller.cropModified || root.controller.cropToolActive) ? "#55f2ce48" : "#36363b"

        ColumnLayout {
            id: cropCol
            anchors.fill: parent
            anchors.margins: 10
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    kind: "Geometry"
                    color: (root.controller.cropModified || root.controller.cropToolActive) ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("裁切与拉直")
                    color: (root.controller.cropModified || root.controller.cropToolActive) ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                ToolbarIconButton {
                    objectName: "resetCropButton"
                    implicitWidth: 22
                    implicitHeight: 22
                    iconKind: "Reset"
                    iconSize: 13
                    enabled: root.controller.hasPhoto && root.controller.cropModified
                    tooltipText: root.controller.trKey("重置几何编辑")
                    onClicked: root.controller.resetCropAndTransform()
                }
            }

            // Primary crop framing toggle button + post-crop output dimensions pill
            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Button {
                    id: cropToggleBtn
                    objectName: "toggleCropFramingButton"
                    Layout.fillWidth: true
                    implicitHeight: 28
                    enabled: root.controller.hasPhoto
                    focusPolicy: Qt.NoFocus
                    readonly property bool active: root.controller.cropToolActive
                    onClicked: root.controller.setCropToolActive(!active)

                    contentItem: Row {
                        spacing: 5
                        anchors.centerIn: parent
                        EditorIcon {
                            width: 14
                            height: 14
                            anchors.verticalCenter: parent.verticalCenter
                            kind: "Geometry"
                            color: cropToggleBtn.active ? "#252110" : "#eeeef2"
                        }
                        Text {
                            text: root.controller.trKey(cropToggleBtn.active ? "完成裁切" : "编辑裁切框")
                            color: cropToggleBtn.active ? "#252110" : "#eeeef2"
                            font.pixelSize: 11
                            font.weight: cropToggleBtn.active ? Font.DemiBold : Font.Medium
                            anchors.verticalCenter: parent.verticalCenter
                        }
                    }
                    background: Rectangle {
                        radius: 4
                        color: cropToggleBtn.active ? "#f2ce48" : (cropToggleBtn.hovered ? "#3a3c43" : "#1c1c1f")
                        border.width: 1
                        border.color: cropToggleBtn.active ? "#f2ce48" : "#444449"
                    }
                }

                Rectangle {
                    implicitHeight: 28
                    implicitWidth: dimLabel.implicitWidth + 12
                    radius: 4
                    color: "#1a1a1d"
                    border.width: 1
                    border.color: "#36363b"
                    Text {
                        id: dimLabel
                        objectName: "croppedDimensionsLabel"
                        anchors.centerIn: parent
                        text: root.controller.croppedDimensionsText
                        color: "#b1b1bc"
                        font.family: "monospace"
                        font.pixelSize: 10
                    }
                }
            }

            // Aspect ratio header + lock & swap buttons
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("画面比例")
                    color: "#b1b1bc"
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }
                ToolbarIconButton {
                    objectName: "cropAspectLockButton"
                    implicitWidth: 24
                    implicitHeight: 24
                    iconKind: root.controller.cropAspectLocked ? "Lock" : "Unlock"
                    iconSize: 13
                    enabled: root.controller.hasPhoto
                    active: root.controller.cropAspectLocked
                    tooltipText: root.controller.trKey(root.controller.cropAspectLocked ? "解锁画面比例" : "锁定画面比例")
                    onClicked: root.controller.toggleCropAspectLock()
                }
                ToolbarIconButton {
                    objectName: "cropAspectSwapButton"
                    implicitWidth: 24
                    implicitHeight: 24
                    iconKind: "Swap"
                    iconSize: 13
                    enabled: root.controller.hasPhoto && root.controller.cropAspectLocked
                    active: root.controller.cropAspectSwapped
                    tooltipText: root.controller.trKey("交换横纵比例")
                    onClicked: root.controller.swapCropAspect()
                }
            }

            // Aspect ratio 3x2 grid pills
            GridLayout {
                Layout.fillWidth: true
                columns: 3
                rowSpacing: 4
                columnSpacing: 4

                Repeater {
                    model: root.aspectPresets
                    delegate: Button {
                        id: aspectBtn
                        objectName: "aspectPreset_" + modelData.id
                        required property var modelData
                        readonly property bool selected: root.controller.cropAspectPreset === modelData.id
                        Layout.fillWidth: true
                        implicitHeight: 24
                        enabled: root.controller.hasPhoto
                        focusPolicy: Qt.NoFocus
                        onClicked: root.controller.setCropAspectPreset(modelData.id)

                        contentItem: Text {
                            text: aspectBtn.modelData.rawLabel
                                  ? aspectBtn.modelData.labelKey
                                  : root.controller.trKey(aspectBtn.modelData.labelKey)
                            color: aspectBtn.selected ? "#252110" : "#eeeef2"
                            font.pixelSize: 10
                            font.weight: aspectBtn.selected ? Font.DemiBold : Font.Medium
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            elide: Text.ElideRight
                        }
                        background: Rectangle {
                            radius: 4
                            color: aspectBtn.selected ? "#f2ce48" : (aspectBtn.hovered ? "#3a3c43" : "#1c1c1f")
                            border.width: 1
                            border.color: aspectBtn.selected ? "#f2ce48" : "#444449"
                        }
                    }
                }
            }

            // Grid overlay mode pills
            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                Repeater {
                    model: root.gridModes
                    delegate: Button {
                        id: gridBtn
                        objectName: "cropGridMode_" + modelData.id
                        required property var modelData
                        readonly property bool selected: root.controller.cropGridMode === modelData.id
                        Layout.fillWidth: true
                        implicitHeight: 24
                        enabled: root.controller.hasPhoto
                        focusPolicy: Qt.NoFocus
                        onClicked: root.controller.setCropGridMode(modelData.id)

                        contentItem: Text {
                            text: root.controller.trKey(gridBtn.modelData.labelKey)
                            color: gridBtn.selected ? "#252110" : "#eeeef2"
                            font.pixelSize: 10
                            font.weight: gridBtn.selected ? Font.DemiBold : Font.Medium
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            elide: Text.ElideRight
                        }
                        background: Rectangle {
                            radius: 4
                            color: gridBtn.selected ? "#f2ce48" : (gridBtn.hovered ? "#3a3c43" : "#1c1c1f")
                            border.width: 1
                            border.color: gridBtn.selected ? "#f2ce48" : "#444449"
                        }
                    }
                }
            }

            // 4 Transform buttons (Rotate L / Rotate R / Flip H / Flip V)
            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                Repeater {
                    model: [
                        { id: "rotL", icon: "RotateLeft", tip: "向左旋转 90°", active: false },
                        { id: "rotR", icon: "RotateRight", tip: "向右旋转 90°", active: false },
                        { id: "flipH", icon: "FlipHorizontal", tip: "水平翻转", active: true },
                        { id: "flipV", icon: "FlipVertical", tip: "垂直翻转", active: true }
                    ]
                    delegate: Button {
                        id: xformBtn
                        objectName: "transformBtn_" + modelData.id
                        required property var modelData
                        readonly property bool isToggled:
                            (modelData.id === "flipH" && Boolean(root.controller.geometryState.flipHorizontal)) ||
                            (modelData.id === "flipV" && Boolean(root.controller.geometryState.flipVertical))
                        Layout.fillWidth: true
                        implicitHeight: 28
                        enabled: root.controller.hasPhoto
                        focusPolicy: Qt.NoFocus
                        hoverEnabled: true
                        ToolTip.visible: hovered
                        ToolTip.delay: 450
                        ToolTip.text: root.controller.trKey(modelData.tip)
                        onClicked: {
                            if (modelData.id === "rotL") root.controller.rotateLeft90()
                            else if (modelData.id === "rotR") root.controller.rotateRight90()
                            else if (modelData.id === "flipH") root.controller.toggleFlipHorizontal()
                            else if (modelData.id === "flipV") root.controller.toggleFlipVertical()
                        }
                        contentItem: Item {
                            EditorIcon {
                                anchors.centerIn: parent
                                width: 15
                                height: 15
                                kind: xformBtn.modelData.icon
                                color: xformBtn.isToggled ? "#f2ce48" : (xformBtn.enabled ? "#eeeef2" : "#787882")
                            }
                        }
                        background: Rectangle {
                            radius: 4
                            color: xformBtn.isToggled ? "#21f2ce48" : (xformBtn.hovered ? "#3a3c43" : "#1c1c1f")
                            border.width: 1
                            border.color: xformBtn.isToggled ? "#f2ce48" : "#444449"
                        }
                    }
                }
            }

            // Straighten slider (-45 .. +45 deg)
            ParameterRow {
                objectName: "straightenSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("拉直")
                value: Number(root.controller.geometryState.straightenDegrees || 0.0)
                from: -45.0
                to: 45.0
                stepSize: 0.1
                defaultValue: 0.0
                decimals: 1
                unit: "°"
                onValueEdited: function(newValue, interactive) {
                    root.controller.setStraightenDegrees(newValue, interactive)
                }
            }

            // Collapsible Position & Size numeric sliders
            Button {
                objectName: "positionSizeToggleButton"
                Layout.fillWidth: true
                implicitHeight: 22
                padding: 0
                focusPolicy: Qt.NoFocus
                onClicked: root.positionExpanded = !root.positionExpanded

                contentItem: RowLayout {
                    spacing: 4
                    Text {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        text: root.controller.trKey("位置与尺寸")
                        color: "#b1b1bc"
                        font.pixelSize: 11
                        elide: Text.ElideRight
                        verticalAlignment: Text.AlignVCenter
                    }
                    EditorIcon {
                        Layout.preferredWidth: 11
                        Layout.preferredHeight: 11
                        kind: "ChevronDown"
                        rotation: root.positionExpanded ? 0 : -90
                        color: "#b1b1bc"
                    }
                }
                background: Rectangle { color: "transparent" }
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: root.positionExpanded
                spacing: 6

                ParameterRow {
                    objectName: "cropLeftSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto
                    label: root.controller.trKey("裁切左边")
                    value: Number(root.controller.geometryState.cropX || 0.0) * 100.0
                    from: 0.0
                    to: 99.0
                    stepSize: 0.5
                    defaultValue: 0.0
                    decimals: 1
                    unit: "%"
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setCropComponentPercent(0, newValue, interactive)
                    }
                }

                ParameterRow {
                    objectName: "cropTopSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto
                    label: root.controller.trKey("裁切上边")
                    value: Number(root.controller.geometryState.cropY || 0.0) * 100.0
                    from: 0.0
                    to: 99.0
                    stepSize: 0.5
                    defaultValue: 0.0
                    decimals: 1
                    unit: "%"
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setCropComponentPercent(1, newValue, interactive)
                    }
                }

                ParameterRow {
                    objectName: "cropWidthSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto
                    label: root.controller.trKey("裁切宽度")
                    value: Number(root.controller.geometryState.cropWidth || 1.0) * 100.0
                    from: 1.0
                    to: 100.0
                    stepSize: 0.5
                    defaultValue: 100.0
                    decimals: 1
                    unit: "%"
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setCropComponentPercent(2, newValue, interactive)
                    }
                }

                ParameterRow {
                    objectName: "cropHeightSliderRow"
                    Layout.fillWidth: true
                    enabled: root.controller.hasPhoto
                    label: root.controller.trKey("裁切高度")
                    value: Number(root.controller.geometryState.cropHeight || 1.0) * 100.0
                    from: 1.0
                    to: 100.0
                    stepSize: 0.5
                    defaultValue: 100.0
                    decimals: 1
                    unit: "%"
                    onValueEdited: function(newValue, interactive) {
                        root.controller.setCropComponentPercent(3, newValue, interactive)
                    }
                }
            }
        }
    }

    // 2. Perspective Card
    Rectangle {
        objectName: "perspectiveCard"
        Layout.fillWidth: true
        implicitHeight: perspCol.implicitHeight + 20
        radius: 6
        color: "#212124"
        border.width: 1
        border.color: root.controller.perspectiveModified ? "#55f2ce48" : "#36363b"

        ColumnLayout {
            id: perspCol
            anchors.fill: parent
            anchors.margins: 10
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    kind: "Perspective"
                    color: root.controller.perspectiveModified ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("透视")
                    color: root.controller.perspectiveModified ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                ToolbarIconButton {
                    objectName: "resetPerspectiveButton"
                    implicitWidth: 22
                    implicitHeight: 22
                    iconKind: "Reset"
                    iconSize: 13
                    enabled: root.controller.hasPhoto && root.controller.perspectiveModified
                    tooltipText: root.controller.trKey("重置透视")
                    onClicked: root.controller.resetPerspective()
                }
            }

            ParameterRow {
                objectName: "perspectiveHorizontalSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("水平透视")
                value: Number(root.controller.geometryState.perspectiveHorizontal || 0.0) * 100.0
                from: -100.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setPerspectiveHorizontal(newValue, interactive)
                }
            }

            ParameterRow {
                objectName: "perspectiveVerticalSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("垂直透视")
                value: Number(root.controller.geometryState.perspectiveVertical || 0.0) * 100.0
                from: -100.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 0
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.setPerspectiveVertical(newValue, interactive)
                }
            }
        }
    }

    // 3 & 4. Lensfun Optics & Defringe Cards
    OpticsCard {
        id: opticsCard
        Layout.fillWidth: true
        controller: root.controller
        onPopupClosed: root.popupClosed()
    }
}
