import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "colorPanel"

    required property var controller
    spacing: 0

    readonly property bool wbModified: root.controller.wbMode !== 0 ||
                                       Math.abs(root.controller.wbDisplayState.tempValue - root.controller.wbDisplayState.tempDefault) > 0.5 ||
                                       Math.abs(root.controller.wbDisplayState.tintValue) > 0.05

    // 1. 白平衡（按 Mac 放在颜色顶部可折叠分区）
    CollapsibleSection {
        Layout.fillWidth: true
        showTopDivider: false
        headerObjectName: "colorWhiteBalanceSectionHeader"
        title: root.controller.trKey("白平衡")
        modified: root.wbModified
        expanded: true
        contentSpacing: 10

        RowLayout {
            Layout.fillWidth: true
            visible: !root.controller.isRasterPhoto
            spacing: 6

            FlatButton {
                objectName: "wbAsShotButton"
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                compact: true
                enabled: root.controller.hasPhoto
                selected: root.controller.wbMode === 0
                text: root.controller.trKey("拍摄时")
                onClicked: root.controller.setWbMode(0)
            }

            FlatButton {
                objectName: "wbCustomButton"
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                compact: true
                enabled: root.controller.hasPhoto
                selected: root.controller.wbMode === 3
                text: root.controller.trKey("自定义")
                onClicked: root.controller.setWbMode(3)
            }
        }

        ParameterRow {
            objectName: "temperatureSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto && !root.controller.rasterRecipeWbLocked
            label: root.controller.trKey("色温")
            value: root.controller.wbDisplayState.tempValue
            from: root.controller.wbDisplayState.tempMin
            to: root.controller.wbDisplayState.tempMax
            stepSize: root.controller.wbDisplayState.tempStep
            defaultValue: root.controller.wbDisplayState.tempDefault
            decimals: 0
            unit: root.controller.wbDisplayState.tempUnit
            onValueEdited: function(newValue, interactive) {
                root.controller.setWbTempDisplayValue(newValue, interactive)
            }
        }

        ParameterRow {
            objectName: "tintSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto && !root.controller.rasterRecipeWbLocked
            label: root.controller.trKey("色调")
            value: root.controller.wbDisplayState.tintValue
            from: root.controller.wbDisplayState.tintMin
            to: root.controller.wbDisplayState.tintMax
            stepSize: 1.0
            defaultValue: 0.0
            decimals: 1
            unit: ""
            onValueEdited: function(newValue, interactive) {
                root.controller.setWbTintDisplayValue(newValue, interactive)
            }
        }
    }

    Rectangle {
        Layout.fillWidth: true
        Layout.preferredHeight: 1
        color: Theme.divider
    }

    // 2. 饱和度与自然饱和度（按 Mac 顺序：饱和度在前，自然饱和度在后）
    ColumnLayout {
        Layout.fillWidth: true
        Layout.topMargin: 8
        Layout.bottomMargin: 8
        spacing: 10

        ParameterRow {
            objectName: "saturationSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("饱和度")
            value: root.controller.saturation * 100.0
            from: -100.0
            to: 100.0
            stepSize: 1.0
            defaultValue: 0.0
            decimals: 1
            unit: "%"
            onValueEdited: function(newValue, interactive) {
                root.controller.setSaturation(newValue / 100.0, interactive)
            }
        }

        ParameterRow {
            objectName: "vibranceSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("自然饱和度")
            value: root.controller.vibrance * 100.0
            from: -100.0
            to: 100.0
            stepSize: 1.0
            defaultValue: 0.0
            decimals: 1
            unit: "%"
            onValueEdited: function(newValue, interactive) {
                root.controller.setVibrance(newValue / 100.0, interactive)
            }
        }
    }

    // 3. HSL
    CollapsibleSection {
        Layout.fillWidth: true
        headerObjectName: "colorHslSectionHeader"
        title: root.controller.trKey("HSL")
        modified: root.controller.hslModified
        expanded: true

        headerTrailing: FlatButton {
            objectName: "resetHslButton"
            visible: root.controller.hslModified
            enabled: root.controller.hasPhoto
            compact: true
            implicitHeight: 22
            leftPadding: 7
            rightPadding: 7
            text: root.controller.trKey("重置")
            onClicked: root.controller.resetHslAll()
        }

        HslMixerCard {
            Layout.fillWidth: true
            controller: root.controller
        }
    }

    // 4. 颜色分级
    CollapsibleSection {
        Layout.fillWidth: true
        headerObjectName: "colorGradingSectionHeader"
        title: root.controller.trKey("颜色分级")
        modified: root.controller.colorGradingModified
        expanded: true

        headerTrailing: FlatButton {
            objectName: "resetColorGradingButton"
            visible: root.controller.colorGradingModified
            enabled: root.controller.hasPhoto
            compact: true
            implicitHeight: 22
            leftPadding: 7
            rightPadding: 7
            text: root.controller.trKey("重置")
            onClicked: root.controller.resetColorGrading()
        }

        ColorGradingCard {
            Layout.fillWidth: true
            controller: root.controller
        }
    }
}
