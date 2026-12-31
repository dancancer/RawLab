import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "colorPanel"

    required property var controller
    spacing: 11

    // White Balance mode toggle (RAW photos support As Shot vs Custom Kelvin/Tint)
    RowLayout {
        Layout.fillWidth: true
        visible: !root.controller.isRasterPhoto
        spacing: 6

        Button {
            objectName: "wbAsShotButton"
            Layout.fillWidth: true
            implicitHeight: 26
            enabled: root.controller.hasPhoto
            focusPolicy: Qt.NoFocus
            readonly property bool selected: root.controller.wbMode === 0
            onClicked: root.controller.setWbMode(0)

            contentItem: Text {
                text: root.controller.trKey("拍摄时")
                color: parent.selected ? "#252110" : "#eeeef2"
                font.pixelSize: 11
                font.weight: parent.selected ? Font.DemiBold : Font.Medium
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 4
                color: parent.selected ? "#f2ce48" : (parent.hovered ? "#3a3c43" : "#212124")
                border.width: 1
                border.color: parent.selected ? "#f2ce48" : "#444449"
            }
        }

        Button {
            objectName: "wbCustomButton"
            Layout.fillWidth: true
            implicitHeight: 26
            enabled: root.controller.hasPhoto
            focusPolicy: Qt.NoFocus
            readonly property bool selected: root.controller.wbMode === 3
            onClicked: root.controller.setWbMode(3)

            contentItem: Text {
                text: root.controller.trKey("自定义")
                color: parent.selected ? "#252110" : "#eeeef2"
                font.pixelSize: 11
                font.weight: parent.selected ? Font.DemiBold : Font.Medium
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 4
                color: parent.selected ? "#f2ce48" : (parent.hovered ? "#3a3c43" : "#212124")
                border.width: 1
                border.color: parent.selected ? "#f2ce48" : "#444449"
            }
        }
    }

    ParameterRow {
        objectName: "temperatureSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto && !(root.controller.isRasterPhoto && root.controller.lookKind === "recipe")
        iconKind: "Temperature"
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
        enabled: root.controller.hasPhoto && !(root.controller.isRasterPhoto && root.controller.lookKind === "recipe")
        iconKind: "Tint"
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

    Rectangle {
        Layout.fillWidth: true
        Layout.preferredHeight: 1
        color: "#36363b"
    }

    ParameterRow {
        objectName: "vibranceSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto
        iconKind: "Vibrance"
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

    ParameterRow {
        objectName: "saturationSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto
        iconKind: "Saturation"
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

    HslMixerCard {
        Layout.fillWidth: true
        controller: root.controller
    }

    ColorGradingCard {
        Layout.fillWidth: true
        controller: root.controller
    }
}
