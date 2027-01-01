import QtQuick
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "lightPanel"

    required property var controller
    spacing: 0

    readonly property bool exposureModified: Math.abs(root.controller.exposureEv) > 0.005 ||
                                             Math.abs(root.controller.contrast) > 0.0005
    readonly property bool tonesModified: Math.abs(root.controller.highlights) > 0.0005 ||
                                          Math.abs(root.controller.shadows) > 0.0005 ||
                                          Math.abs(root.controller.whitePoint) > 0.0005 ||
                                          Math.abs(root.controller.blackPoint) > 0.0005
    readonly property bool curveSectionModified: Math.abs(root.controller.sCurve) > 0.0005 ||
                                                 root.controller.toneCurveModified

    // 1. 曝光（曝光、对比度）
    CollapsibleSection {
        Layout.fillWidth: true
        showTopDivider: false
        headerObjectName: "lightExposureSectionHeader"
        title: root.controller.trKey("曝光")
        modified: root.exposureModified
        expanded: true
        contentSpacing: 10

        ParameterRow {
            objectName: "exposureSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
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
    }

    // 2. 明暗（高光、阴影、白场、黑场）
    CollapsibleSection {
        Layout.fillWidth: true
        headerObjectName: "lightTonesSectionHeader"
        title: root.controller.trKey("明暗")
        modified: root.tonesModified
        expanded: true
        contentSpacing: 10

        ParameterRow {
            objectName: "highlightsSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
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
            objectName: "whitePointSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("白场")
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
            label: root.controller.trKey("黑场")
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
    }

    // 3. 曲线（色调曲线滑杆 + 多点/参数曲线）
    CollapsibleSection {
        Layout.fillWidth: true
        headerObjectName: "lightCurveSectionHeader"
        title: root.controller.trKey("曲线")
        modified: root.curveSectionModified
        expanded: true
        contentSpacing: 10

        headerTrailing: FlatButton {
            objectName: "resetToneCurveButton"
            visible: root.controller.toneCurveModified
            enabled: root.controller.hasPhoto
            compact: true
            implicitHeight: 22
            leftPadding: 7
            rightPadding: 7
            text: root.controller.trKey("重置")
            onClicked: root.controller.resetToneCurveAll()
        }

        ParameterRow {
            objectName: "sCurveSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto && root.controller.lookKind !== "recipe" && !root.controller.toneCurveMasterCustom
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

        ToneCurveCard {
            Layout.fillWidth: true
            controller: root.controller
        }
    }
}
