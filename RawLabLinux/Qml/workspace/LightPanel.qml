import QtQuick
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "lightPanel"

    required property var controller
    spacing: 11

    ParameterRow {
        objectName: "exposureSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto
        iconKind: "Exposure"
        label: root.controller.trKey("曝光")
        value: root.controller.exposureEv
        from: root.controller.exposureMinEv
        to: root.controller.exposureMaxEv
        stepSize: 0.05
        defaultValue: 0.0
        decimals: 2
        unit: "EV"
        onValueEdited: function(newValue, interactive) {
            root.controller.setExposureEv(newValue, interactive)
        }
    }

    ParameterRow {
        objectName: "contrastSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto
        iconKind: "Contrast"
        label: root.controller.trKey("对比度")
        value: root.controller.contrast * 100.0
        from: -100.0
        to: 100.0
        stepSize: 1.0
        defaultValue: 0.0
        decimals: 1
        unit: "%"
        onValueEdited: function(newValue, interactive) {
            root.controller.setContrast(newValue / 100.0, interactive)
        }
    }

    ParameterRow {
        objectName: "highlightsSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto
        iconKind: "Highlights"
        label: root.controller.trKey("高光")
        value: root.controller.highlights * 100.0
        from: -100.0
        to: 100.0
        stepSize: 1.0
        defaultValue: 0.0
        decimals: 1
        unit: "%"
        onValueEdited: function(newValue, interactive) {
            root.controller.setHighlights(newValue / 100.0, interactive)
        }
    }

    ParameterRow {
        objectName: "shadowsSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto
        iconKind: "Shadows"
        label: root.controller.trKey("阴影")
        value: root.controller.shadows * 100.0
        from: -100.0
        to: 100.0
        stepSize: 1.0
        defaultValue: 0.0
        decimals: 1
        unit: "%"
        onValueEdited: function(newValue, interactive) {
            root.controller.setShadows(newValue / 100.0, interactive)
        }
    }

    ParameterRow {
        objectName: "sCurveSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto && root.controller.lookKind !== "recipe" && !root.controller.toneCurveMasterCustom
        iconKind: "ToneCurve"
        label: root.controller.trKey("色调曲线")
        value: root.controller.sCurve * 100.0
        from: -100.0
        to: 100.0
        stepSize: 1.0
        defaultValue: 0.0
        decimals: 1
        unit: "%"
        onValueEdited: function(newValue, interactive) {
            root.controller.setSCurve(newValue / 100.0, interactive)
        }
    }

    ParameterRow {
        objectName: "whitePointSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto
        iconKind: "WhitePoint"
        label: root.controller.trKey("白色色阶")
        value: root.controller.whitePoint * 100.0
        from: -100.0
        to: 100.0
        stepSize: 1.0
        defaultValue: 0.0
        decimals: 1
        unit: "%"
        onValueEdited: function(newValue, interactive) {
            root.controller.setWhitePoint(newValue / 100.0, interactive)
        }
    }

    ParameterRow {
        objectName: "blackPointSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto
        iconKind: "BlackPoint"
        label: root.controller.trKey("黑色色阶")
        value: root.controller.blackPoint * 100.0
        from: -100.0
        to: 100.0
        stepSize: 1.0
        defaultValue: 0.0
        decimals: 1
        unit: "%"
        onValueEdited: function(newValue, interactive) {
            root.controller.setBlackPoint(newValue / 100.0, interactive)
        }
    }

    ToneCurveCard {
        Layout.fillWidth: true
        controller: root.controller
    }
}
