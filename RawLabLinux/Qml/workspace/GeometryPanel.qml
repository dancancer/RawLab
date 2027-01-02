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

    spacing: 0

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

    // 1. 裁切与拉直
    CollapsibleSection {
        objectName: "cropStraightenCard"
        Layout.fillWidth: true
        showTopDivider: false
        headerObjectName: "geometryCropSectionHeader"
        title: root.controller.trKey("裁切与拉直")
        modified: root.controller.cropModified || root.controller.cropToolActive
        expanded: true
        contentSpacing: 8

        headerTrailing: ToolbarIconButton {
            objectName: "resetCropButton"
            visible: root.controller.cropModified
            implicitWidth: 24
            implicitHeight: 24
            iconKind: "Reset"
            iconSize: 13
            enabled: root.controller.hasPhoto && root.controller.cropModified
            tooltipText: root.controller.trKey("重置几何编辑")
            onClicked: root.controller.resetCropAndTransform()
        }

        // Primary crop framing toggle button + post-crop output dimensions readout
        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            FlatButton {
                id: cropToggleBtn
                objectName: "toggleCropFramingButton"
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                compact: true
                implicitHeight: Theme.controlHeight
                enabled: root.controller.hasPhoto
                selected: root.controller.cropToolActive
                iconKind: "Geometry"
                iconSize: 14
                text: root.controller.trKey(root.controller.cropToolActive ? "完成裁切" : "编辑裁切框")
                onClicked: root.controller.setCropToolActive(!root.controller.cropToolActive)
            }

            Rectangle {
                implicitHeight: Theme.controlHeight
                implicitWidth: dimLabel.implicitWidth + 12
                radius: Theme.radiusControl
                color: Theme.inputSurface
                Text {
                    id: dimLabel
                    objectName: "croppedDimensionsLabel"
                    anchors.centerIn: parent
                    text: root.controller.croppedDimensionsText
                    color: Theme.muted
                    font.family: "monospace"
                    font.pixelSize: Theme.captionSize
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
                color: Theme.muted
                font.pixelSize: Theme.captionSize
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
                delegate: FlatButton {
                    objectName: "aspectPreset_" + modelData.id
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    compact: true
                    enabled: root.controller.hasPhoto
                    selected: root.controller.cropAspectPreset === modelData.id
                    text: modelData.rawLabel ? modelData.labelKey : root.controller.trKey(modelData.labelKey)
                    onClicked: root.controller.setCropAspectPreset(modelData.id)
                }
            }
        }

        // Grid overlay mode pills
        RowLayout {
            Layout.fillWidth: true
            spacing: 4

            Repeater {
                model: root.gridModes
                delegate: FlatButton {
                    objectName: "cropGridMode_" + modelData.id
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    compact: true
                    enabled: root.controller.hasPhoto
                    selected: root.controller.cropGridMode === modelData.id
                    text: root.controller.trKey(modelData.labelKey)
                    onClicked: root.controller.setCropGridMode(modelData.id)
                }
            }
        }

        // 4 Transform buttons (Rotate L / Rotate R / Flip H / Flip V)
        RowLayout {
            Layout.fillWidth: true
            spacing: 4

            Repeater {
                model: [
                    { id: "rotL", icon: "RotateLeft", tip: "向左旋转 90°" },
                    { id: "rotR", icon: "RotateRight", tip: "向右旋转 90°" },
                    { id: "flipH", icon: "FlipHorizontal", tip: "水平翻转" },
                    { id: "flipV", icon: "FlipVertical", tip: "垂直翻转" }
                ]
                delegate: FlatButton {
                    objectName: "transformBtn_" + modelData.id
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    implicitHeight: Theme.controlHeight
                    enabled: root.controller.hasPhoto
                    iconKind: modelData.icon
                    iconSize: 15
                    selected: (modelData.id === "flipH" && Boolean(root.controller.geometryState.flipHorizontal)) ||
                              (modelData.id === "flipV" && Boolean(root.controller.geometryState.flipVertical))
                    tooltipText: root.controller.trKey(modelData.tip)
                    onClicked: {
                        if (modelData.id === "rotL") root.controller.rotateLeft90()
                        else if (modelData.id === "rotR") root.controller.rotateRight90()
                        else if (modelData.id === "flipH") root.controller.toggleFlipHorizontal()
                        else if (modelData.id === "flipV") root.controller.toggleFlipVertical()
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
            from: -45.0; to: 45.0; stepSize: 0.1; defaultValue: 0.0; decimals: 1; unit: "°"
            onValueEdited: function(newValue, interactive) { root.controller.setStraightenDegrees(newValue, interactive) }
        }

        // Collapsible Position & Size numeric sliders
        Button {
            objectName: "positionSizeToggleButton"
            Layout.fillWidth: true
            implicitHeight: 24
            padding: 0
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            onClicked: root.positionExpanded = !root.positionExpanded

            contentItem: RowLayout {
                spacing: 6
                EditorIcon {
                    Layout.preferredWidth: 10
                    Layout.preferredHeight: 10
                    kind: "ChevronDown"
                    rotation: root.positionExpanded ? 0 : -90
                    color: Theme.muted
                }
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("位置与尺寸")
                    color: Theme.foreground
                    font.pixelSize: Theme.captionSize
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    verticalAlignment: Text.AlignVCenter
                }
            }
            background: Rectangle {
                radius: Theme.radiusSmall
                color: parent.hovered ? Theme.hoverSurface : "transparent"
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: root.positionExpanded
            spacing: 8

            ParameterRow {
                objectName: "cropLeftSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("裁切左边")
                value: Number(root.controller.geometryState.cropX || 0.0) * 100.0
                from: 0.0; to: 99.0; stepSize: 0.5; defaultValue: 0.0; decimals: 1; unit: "%"
                onValueEdited: function(newValue, interactive) { root.controller.setCropComponentPercent(0, newValue, interactive) }
            }

            ParameterRow {
                objectName: "cropTopSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("裁切上边")
                value: Number(root.controller.geometryState.cropY || 0.0) * 100.0
                from: 0.0; to: 99.0; stepSize: 0.5; defaultValue: 0.0; decimals: 1; unit: "%"
                onValueEdited: function(newValue, interactive) { root.controller.setCropComponentPercent(1, newValue, interactive) }
            }

            ParameterRow {
                objectName: "cropWidthSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("裁切宽度")
                value: Number(root.controller.geometryState.cropWidth || 1.0) * 100.0
                from: 1.0; to: 100.0; stepSize: 0.5; defaultValue: 100.0; decimals: 1; unit: "%"
                onValueEdited: function(newValue, interactive) { root.controller.setCropComponentPercent(2, newValue, interactive) }
            }

            ParameterRow {
                objectName: "cropHeightSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                label: root.controller.trKey("裁切高度")
                value: Number(root.controller.geometryState.cropHeight || 1.0) * 100.0
                from: 1.0; to: 100.0; stepSize: 0.5; defaultValue: 100.0; decimals: 1; unit: "%"
                onValueEdited: function(newValue, interactive) { root.controller.setCropComponentPercent(3, newValue, interactive) }
            }
        }
    }

    // 2. 透视
    CollapsibleSection {
        objectName: "perspectiveCard"
        Layout.fillWidth: true
        headerObjectName: "geometryPerspectiveSectionHeader"
        title: root.controller.trKey("透视")
        modified: root.controller.perspectiveModified
        expanded: true
        contentSpacing: 10

        headerTrailing: ToolbarIconButton {
            objectName: "resetPerspectiveButton"
            visible: root.controller.perspectiveModified
            implicitWidth: 24
            implicitHeight: 24
            iconKind: "Reset"
            iconSize: 13
            enabled: root.controller.hasPhoto && root.controller.perspectiveModified
            tooltipText: root.controller.trKey("重置透视")
            onClicked: root.controller.resetPerspective()
        }

        ParameterRow {
            objectName: "perspectiveHorizontalSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("水平透视")
            value: Number(root.controller.geometryState.perspectiveHorizontal || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setPerspectiveHorizontal(newValue, interactive) }
        }

        ParameterRow {
            objectName: "perspectiveVerticalSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("垂直透视")
            value: Number(root.controller.geometryState.perspectiveVertical || 0.0) * 100.0
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
            onValueEdited: function(newValue, interactive) { root.controller.setPerspectiveVertical(newValue, interactive) }
        }
    }

    // 3 & 4. 镜头校正与去边
    OpticsCard {
        id: opticsCard
        Layout.fillWidth: true
        controller: root.controller
        onPopupClosed: root.popupClosed()
    }
}
