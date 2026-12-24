import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "analogPanel"

    required property var controller
    visible: root.controller.analogAvailable
    spacing: 10

    readonly property var diffState: root.controller.analogDiffusion
    readonly property var filmState: root.controller.analogFilm
    readonly property var catalog: root.controller.analogCatalog

    function stockNames() {
        const list = (root.catalog && root.catalog.stocks) ? root.catalog.stocks : []
        if (list.length === 0) return ["Portra 160"]
        const out = []
        for (let i = 0; i < list.length; ++i) {
            out.push(list[i].name || "Portra 160")
        }
        return out
    }

    function diffusionFamilies() {
        const list = (root.catalog && root.catalog.diffusion) ? root.catalog.diffusion : []
        const seen = {}
        const out = []
        for (let i = 0; i < list.length; ++i) {
            const f = list[i].family || ""
            if (f.length > 0 && !seen[f]) {
                seen[f] = true
                out.push(f)
            }
        }
        return out.length > 0 ? out : ["Shadow-Retaining Mist"]
    }

    component DarkCombo: ComboBox {
        id: combo
        Layout.preferredHeight: 28
        focusPolicy: Qt.NoFocus
        contentItem: Text {
            leftPadding: 8
            rightPadding: 22
            text: combo.displayText
            color: "#eeeef2"
            font.pixelSize: 12
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 4
            color: "#212124"
            border.width: 1
            border.color: combo.popup.visible ? "#f2ce48" : "#444449"
        }
        delegate: ItemDelegate {
            width: Math.max(0, combo.width - 8)
            height: 28
            highlighted: combo.highlightedIndex === index
            contentItem: Text {
                text: modelData
                color: highlighted ? "#f2ce48" : "#eeeef2"
                font.pixelSize: 12
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                color: highlighted ? "#41454d" : "transparent"
            }
        }
        popup: Popup {
            y: combo.height + 2
            width: combo.width
            padding: 4
            contentItem: ListView {
                clip: true
                implicitHeight: Math.min(contentHeight, 320)
                model: combo.popup.visible ? combo.delegateModel : null
                currentIndex: combo.highlightedIndex
            }
            background: Rectangle {
                radius: 5
                color: "#292c32"
                border.width: 1
                border.color: "#444449"
            }
        }
    }

    Rectangle {
        Layout.fillWidth: true
        Layout.preferredHeight: 1
        color: "#444449"
    }

    // 1. Optical Diffusion
    RowLayout {
        Layout.fillWidth: true
        spacing: 6

        Text {
            Layout.fillWidth: true
            text: root.controller.trKey("1. 物理柔光镜")
            color: root.diffState.enabled ? "#f2ce48" : "#eeeef2"
            font.pixelSize: 12
            font.weight: Font.DemiBold
        }

        DarkSwitch {
            objectName: "analogDiffusionSwitch"
            checkedState: Boolean(root.diffState.enabled)
            onToggled: root.controller.updateAnalogOpticalDiffusion({ "enabled": checked }, false)
        }
    }

    ColumnLayout {
        Layout.fillWidth: true
        visible: Boolean(root.diffState.enabled)
        spacing: 8

        DarkCombo {
            id: diffFamilyCombo
            Layout.fillWidth: true
            model: root.diffusionFamilies()
            function syncIdx() {
                const idx = model.indexOf(root.diffState.family || "")
                if (idx >= 0 && currentIndex !== idx) currentIndex = idx
            }
            Component.onCompleted: syncIdx()
            onModelChanged: syncIdx()
            onActivated: function(index) {
                root.controller.updateAnalogOpticalDiffusion({ "family": model[index] }, false)
            }
            Connections {
                target: root.controller
                function onAdjustmentsChanged() { diffFamilyCombo.syncIdx() }
                function onCatalogChanged() { diffFamilyCombo.syncIdx() }
            }
        }

        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Bloom"
            label: root.controller.trKey("外观强度")
            value: Number(root.diffState.intensity !== undefined ? root.diffState.intensity : 1.0) * 100.0
            from: 0.0
            to: 300.0
            stepSize: 5.0
            defaultValue: 100.0
            decimals: 0
            unit: "%"
            onValueEdited: function(newValue, interactive) {
                root.controller.updateAnalogOpticalDiffusion({ "intensity": newValue / 100.0 }, interactive)
            }
        }
    }

    // 2. Film Emulsion (Schema v26 print + negative_scan)
    RowLayout {
        Layout.fillWidth: true
        spacing: 6

        Text {
            Layout.fillWidth: true
            text: root.controller.trKey("2. 胶片显影")
            color: root.filmState.enabled ? "#f2ce48" : "#eeeef2"
            font.pixelSize: 12
            font.weight: Font.DemiBold
        }

        DarkSwitch {
            objectName: "analogFilmSwitch"
            checkedState: Boolean(root.filmState.enabled)
            onToggled: root.controller.updateAnalogFilmEmulsion({ "enabled": checked }, false)
        }
    }

    ColumnLayout {
        Layout.fillWidth: true
        visible: Boolean(root.filmState.enabled)
        spacing: 8

        DarkCombo {
            id: filmStockCombo
            Layout.fillWidth: true
            model: root.stockNames()
            function syncIdx() {
                const idx = model.indexOf(root.filmState.stock || "")
                if (idx >= 0 && currentIndex !== idx) currentIndex = idx
            }
            Component.onCompleted: syncIdx()
            onModelChanged: syncIdx()
            onActivated: function(index) {
                root.controller.updateAnalogFilmEmulsion({ "stock": model[index] }, false)
            }
            Connections {
                target: root.controller
                function onAdjustmentsChanged() { filmStockCombo.syncIdx() }
                function onCatalogChanged() { filmStockCombo.syncIdx() }
            }
        }

        // Output Mode: Optical Print vs Negative Scan (v26)
        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Button {
                objectName: "analogPrintModeBtn"
                Layout.fillWidth: true
                implicitHeight: 24
                focusPolicy: Qt.NoFocus
                readonly property bool selected: (root.filmState.output_mode || "print") !== "negative_scan"
                onClicked: root.controller.updateAnalogFilmEmulsion({ "output_mode": "print" }, false)
                contentItem: Text {
                    text: root.controller.trKey("相纸印相")
                    color: parent.selected ? "#252110" : "#eeeef2"
                    font.pixelSize: 11
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 4
                    color: parent.selected ? "#f2ce48" : "#212124"
                    border.width: 1
                    border.color: parent.selected ? "#f2ce48" : "#444449"
                }
            }

            Button {
                objectName: "analogNegativeScanModeBtn"
                Layout.fillWidth: true
                implicitHeight: 24
                focusPolicy: Qt.NoFocus
                readonly property bool selected: (root.filmState.output_mode || "print") === "negative_scan"
                onClicked: root.controller.updateAnalogFilmEmulsion({ "output_mode": "negative_scan" }, false)
                contentItem: Text {
                    text: root.controller.trKey("底片扫描")
                    color: parent.selected ? "#252110" : "#eeeef2"
                    font.pixelSize: 11
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 4
                    color: parent.selected ? "#f2ce48" : "#212124"
                    border.width: 1
                    border.color: parent.selected ? "#f2ce48" : "#444449"
                }
            }
        }

        ParameterRow {
            Layout.fillWidth: true
            iconKind: "Strength"
            label: root.controller.trKey("外观强度")
            value: Number(root.filmState.strength !== undefined ? root.filmState.strength : 1.0) * 100.0
            from: 0.0
            to: 100.0
            stepSize: 1.0
            defaultValue: 100.0
            decimals: 0
            unit: "%"
            onValueEdited: function(newValue, interactive) {
                root.controller.updateAnalogFilmEmulsion({ "strength": newValue / 100.0 }, interactive)
            }
        }

        // Negative Scan v26 controls
        ColumnLayout {
            Layout.fillWidth: true
            visible: (root.filmState.output_mode || "print") === "negative_scan"
            spacing: 8
            readonly property var scanState: root.filmState.negative_scan || ({})

            ParameterRow {
                Layout.fillWidth: true
                iconKind: "Exposure"
                label: root.controller.trKey("曝光")
                value: Number(parent.scanState.exposure_ev || 0.0)
                from: -4.0
                to: 4.0
                stepSize: 0.05
                defaultValue: 0.0
                decimals: 2
                unit: "EV"
                onValueEdited: function(newValue, interactive) {
                    root.controller.updateAnalogFilmEmulsion({ "negative_scan": { "exposure_ev": newValue } }, interactive)
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                iconKind: "Contrast"
                label: root.controller.trKey("对比度")
                value: Number(parent.scanState.contrast !== undefined ? parent.scanState.contrast : 1.0)
                from: 0.5
                to: 2.0
                stepSize: 0.05
                defaultValue: 1.0
                decimals: 2
                unit: ""
                onValueEdited: function(newValue, interactive) {
                    root.controller.updateAnalogFilmEmulsion({ "negative_scan": { "contrast": newValue } }, interactive)
                }
            }
        }
    }
}
