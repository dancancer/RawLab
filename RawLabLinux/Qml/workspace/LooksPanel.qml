import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "looksPanel"

    required property var controller
    property bool recipesExpanded: true
    property bool bundledExpanded: true

    signal savePresetRequested()
    signal focusFinished()

    spacing: 10

    // Neutral reset button
    Button {
        objectName: "neutralLookButton"
        Layout.fillWidth: true
        implicitHeight: 30
        enabled: root.controller.hasPhoto
        focusPolicy: Qt.NoFocus
        readonly property bool isNeutral: root.controller.lookKind === "neutral"
        onClicked: root.controller.setNeutralLook()

        contentItem: RowLayout {
            spacing: 6
            EditorIcon {
                Layout.preferredWidth: 15
                Layout.preferredHeight: 15
                kind: "Neutral"
                color: parent.parent.isNeutral ? "#252110" : "#b1b1bc"
            }
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("中性")
                color: parent.parent.isNeutral ? "#252110" : "#eeeef2"
                font.pixelSize: 12
                font.weight: parent.parent.isNeutral ? Font.DemiBold : Font.Medium
                verticalAlignment: Text.AlignVCenter
            }
        }
        background: Rectangle {
            radius: 4
            color: parent.isNeutral ? "#f2ce48" : (parent.hovered ? "#3a3c43" : "#212124")
            border.width: 1
            border.color: parent.isNeutral ? "#f2ce48" : "#444449"
        }
    }

    // Look strength slider (0..200%)
    ParameterRow {
        objectName: "lookStrengthSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto && root.controller.lookKind !== "neutral"
        iconKind: "Strength"
        label: root.controller.trKey("外观强度")
        value: root.controller.lookStrength * 100.0
        from: 0.0
        to: 200.0
        stepSize: 1.0
        defaultValue: 100.0
        decimals: 0
        unit: "%"
        onValueEdited: function(newValue, interactive) {
            root.controller.setLookStrength(newValue / 100.0, interactive)
        }
    }

    // LUT assets unavailable notice (non-blocking)
    Rectangle {
        visible: !root.controller.lutAssetsAvailable
        Layout.fillWidth: true
        implicitHeight: lutNoticeText.implicitHeight + 12
        radius: 4
        color: "#2b2422"
        border.width: 1
        border.color: "#7a4d42"

        Text {
            id: lutNoticeText
            anchors.fill: parent
            anchors.margins: 6
            text: root.controller.trKey("内置 LUT 资源未就绪")
            color: "#ffb09b"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
    }

    // User Presets
    UserPresetsSection {
        Layout.fillWidth: true
        controller: root.controller
        onSavePresetRequested: root.savePresetRequested()
        onFocusFinished: root.focusFinished()
    }

    // Master Recipes (14)
    Button {
        Layout.fillWidth: true
        implicitHeight: 24
        padding: 0
        focusPolicy: Qt.NoFocus
        onClicked: root.recipesExpanded = !root.recipesExpanded
        contentItem: RowLayout {
            spacing: 6
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("大师配方") + " (" + root.controller.masterRecipes.length + ")"
                color: "#b1b1bc"
                font.pixelSize: 11
                font.weight: Font.DemiBold
                verticalAlignment: Text.AlignVCenter
            }
            EditorIcon {
                Layout.preferredWidth: 12
                Layout.preferredHeight: 12
                kind: "ChevronDown"
                rotation: root.recipesExpanded ? 0 : -90
                color: "#b1b1bc"
            }
        }
        background: Rectangle { color: "transparent" }
    }

    ColumnLayout {
        Layout.fillWidth: true
        visible: root.recipesExpanded
        spacing: 5

        Button {
            objectName: "applyRecipeFromOriginalButton"
            Layout.fillWidth: true
            implicitHeight: 26
            enabled: root.controller.hasPhoto && root.controller.canApplyRecipeFromOriginal
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            opacity: enabled ? 1.0 : 0.45
            ToolTip.visible: hovered
            ToolTip.delay: 500
            ToolTip.text: root.controller.trKey("把曝光、色温、色调、高光和阴影恢复到原片，再套用当前配方")
            onClicked: root.controller.applyCurrentRecipeFromOriginal()

            contentItem: Text {
                text: root.controller.trKey("从原片套用")
                color: parent.enabled ? "#eeeef2" : "#8e8e98"
                font.pixelSize: 11
                font.weight: Font.Medium
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
            }

            background: Rectangle {
                radius: 4
                color: (parent.enabled && parent.hovered) ? "#32343a" : "#212124"
                border.width: 1
                border.color: parent.enabled ? "#444449" : "#303035"
            }
        }

        Repeater {
            model: root.controller.masterRecipes

            delegate: Button {
                required property var modelData
                readonly property bool isActive: root.controller.lookKind === "recipe" && root.controller.lookId === modelData.id

                Layout.fillWidth: true
                implicitHeight: 46
                leftPadding: 6
                rightPadding: 8
                topPadding: 5
                bottomPadding: 5
                enabled: root.controller.hasPhoto && Boolean(modelData.available)
                hoverEnabled: true
                focusPolicy: Qt.NoFocus
                ToolTip.visible: hovered && Boolean(modelData.summary)
                ToolTip.delay: 500
                ToolTip.text: modelData.summary || ""
                onClicked: root.controller.applyMasterRecipe(modelData.id)

                contentItem: RowLayout {
                    spacing: 8

                    Rectangle {
                        Layout.preferredWidth: 34
                        Layout.preferredHeight: 34
                        radius: 4
                        color: "#1c1c1e"
                        clip: true

                        Image {
                            anchors.fill: parent
                            source: modelData.artworkUrl || ""
                            fillMode: Image.PreserveAspectCrop
                            visible: source.toString().length > 0
                            asynchronous: true
                            sourceSize.width: 68
                            sourceSize.height: 68
                        }

                        EditorIcon {
                            anchors.centerIn: parent
                            width: 16
                            height: 16
                            kind: "Film"
                            visible: !(modelData.artworkUrl && modelData.artworkUrl.length > 0)
                            color: "#848490"
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 1

                        Text {
                            Layout.fillWidth: true
                            text: modelData.name || ""
                            color: isActive ? "#f2ce48" : "#eeeef2"
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                        }

                        Text {
                            Layout.fillWidth: true
                            text: modelData.subtitle || ""
                            color: "#b1b1bc"
                            font.pixelSize: 10
                            elide: Text.ElideRight
                        }
                    }
                }

                background: Rectangle {
                    radius: 4
                    color: isActive ? "#2a2820" : (parent.hovered ? "#32343a" : "#212124")
                    border.width: 1
                    border.color: isActive ? "#f2ce48" : "#36363b"
                }
            }
        }
    }

    // Bundled Looks (24)
    Button {
        Layout.fillWidth: true
        implicitHeight: 24
        padding: 0
        focusPolicy: Qt.NoFocus
        onClicked: root.bundledExpanded = !root.bundledExpanded
        contentItem: RowLayout {
            spacing: 6
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("内置外观") + " (" + root.controller.bundledLooks.length + ")"
                color: "#b1b1bc"
                font.pixelSize: 11
                font.weight: Font.DemiBold
                verticalAlignment: Text.AlignVCenter
            }
            EditorIcon {
                Layout.preferredWidth: 12
                Layout.preferredHeight: 12
                kind: "ChevronDown"
                rotation: root.bundledExpanded ? 0 : -90
                color: "#b1b1bc"
            }
        }
        background: Rectangle { color: "transparent" }
    }

    GridLayout {
        Layout.fillWidth: true
        visible: root.bundledExpanded
        columns: 2
        columnSpacing: 6
        rowSpacing: 6

        Repeater {
            model: root.controller.bundledLooks

            delegate: Button {
                required property var modelData
                readonly property bool isActive: root.controller.lookKind === "builtin" && root.controller.lookId === modelData.id

                Layout.fillWidth: true
                implicitHeight: 68
                padding: 5
                enabled: root.controller.hasPhoto && Boolean(modelData.available)
                hoverEnabled: true
                focusPolicy: Qt.NoFocus
                onClicked: root.controller.applyBundledLook(modelData.id)

                contentItem: ColumnLayout {
                    spacing: 4

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        radius: 3
                        color: "#1c1c1e"
                        clip: true

                        Image {
                            anchors.fill: parent
                            source: modelData.artworkUrl || ""
                            fillMode: Image.PreserveAspectCrop
                            visible: source.toString().length > 0
                            asynchronous: true
                            sourceSize.width: 120
                            sourceSize.height: 80
                        }

                        EditorIcon {
                            anchors.centerIn: parent
                            width: 18
                            height: 18
                            kind: "Film"
                            visible: !(modelData.artworkUrl && modelData.artworkUrl.length > 0)
                            color: "#848490"
                        }
                    }

                    Text {
                        Layout.fillWidth: true
                        text: modelData.name || ""
                        color: isActive ? "#f2ce48" : "#eeeef2"
                        font.pixelSize: 10
                        font.weight: isActive ? Font.DemiBold : Font.Medium
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignHCenter
                    }
                }

                background: Rectangle {
                    radius: 4
                    color: isActive ? "#2a2820" : (parent.hovered ? "#32343a" : "#212124")
                    border.width: 1
                    border.color: isActive ? "#f2ce48" : "#36363b"
                }
            }
        }
    }

    AnalogPanel {
        Layout.fillWidth: true
        controller: root.controller
    }
}
