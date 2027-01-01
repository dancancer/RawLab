import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "looksPanel"

    required property var controller
    property bool panelActive: visible
    property Item scrollViewport: null
    property bool recipesExpanded: true
    property bool bundledExpanded: true

    // 实时小图尺寸集中定义在此，方便后续按审阅反馈统一微调。
    readonly property QtObject previewMetrics: QtObject {
        readonly property real aspectRatio: 4.0 / 3.0
        readonly property int recipePreviewWidth: 60
        readonly property int recipePreviewHeight: Math.round(recipePreviewWidth / aspectRatio)
        readonly property int recipeFallbackSize: 34
        readonly property int recipeCornerRadius: 4
        readonly property int bundledCardPadding: 5
        readonly property int bundledCornerRadius: 3
        readonly property int bundledFallbackArtworkSize: 46
        readonly property int bundledFallbackIconSize: 18
        readonly property int bundledCardLabelAreaHeight: 18
    }

    readonly property real bundledCardInnerWidth: Math.max(
        40,
        (bundledLooksGrid.width - bundledLooksGrid.columnSpacing) / 2 - previewMetrics.bundledCardPadding * 2
    )
    readonly property real bundledPreviewHeight: Math.round(bundledCardInnerWidth / previewMetrics.aspectRatio)

    signal savePresetRequested()
    signal focusFinished()

    function updateVisiblePreviewItems() {
        if (!controller || !controller.lookPreviews) return
        const active = root.panelActive && root.visible
        controller.lookPreviews.setPanelVisible(active)
        controller.lookPreviews.setRecipesExpanded(root.recipesExpanded)
        controller.lookPreviews.setBundledExpanded(root.bundledExpanded)
        if (!active) {
            controller.lookPreviews.setVisibleMasterRecipeIds([])
            controller.lookPreviews.setVisibleBundledLookIds([])
            return
        }
        const vp = root.scrollViewport
        const vpHeight = vp ? vp.height : 0
        function collectVisible(repeater, expanded) {
            if (!expanded || !repeater) return []
            if (vp && vpHeight <= 0) return []
            const ids = []
            for (let i = 0; i < repeater.count; ++i) {
                const item = repeater.itemAt(i)
                if (!item || !item.visible || item.height <= 0) continue
                if (vp) {
                    const topLeft = item.mapToItem(vp, 0, 0)
                    const bottom = topLeft.y + item.height
                    if (bottom <= 0 || topLeft.y >= vpHeight) continue
                }
                const id = item.lookPreviewId
                if (id && id.length > 0) ids.push(id)
            }
            return ids
        }
        controller.lookPreviews.setVisibleMasterRecipeIds(collectVisible(masterRecipeRepeater, root.recipesExpanded))
        controller.lookPreviews.setVisibleBundledLookIds(collectVisible(bundledLookRepeater, root.bundledExpanded))
    }

    function scheduleVisibilitySync() {
        Qt.callLater(updateVisiblePreviewItems)
    }

    onPanelActiveChanged: scheduleVisibilitySync()
    onVisibleChanged: scheduleVisibilitySync()
    onRecipesExpandedChanged: scheduleVisibilitySync()
    onBundledExpandedChanged: scheduleVisibilitySync()
    onWidthChanged: scheduleVisibilitySync()
    onHeightChanged: scheduleVisibilitySync()
    Component.onCompleted: scheduleVisibilitySync()

    Connections {
        target: root.scrollViewport
        ignoreUnknownSignals: true
        function onHeightChanged() { root.scheduleVisibilitySync() }
    }
    Connections {
        target: root.scrollViewport ? root.scrollViewport.contentItem : null
        ignoreUnknownSignals: true
        function onContentYChanged() { root.scheduleVisibilitySync() }
        function onContentHeightChanged() { root.scheduleVisibilitySync() }
    }
    Connections {
        target: root.controller
        function onCatalogChanged() { root.scheduleVisibilitySync() }
    }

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

    // 大师配方与内置外观标题行右侧共用的“实时预览”同步开关按钮。
    component LivePreviewToggleButton: Button {
        id: toggleBtn
        readonly property bool isOn: Boolean(root.controller.lookPreviews && root.controller.lookPreviews.livePreviewsEnabled)
        implicitWidth: 22
        implicitHeight: 22
        padding: 0
        hoverEnabled: true
        focusPolicy: Qt.NoFocus
        // 不用 checkable: true，避免点击时破坏与 livePreviewsEnabled 的同步绑定；状态与读屏均绑定到 isOn。
        onClicked: if (root.controller.lookPreviews) root.controller.lookPreviews.toggleLivePreviews()

        ToolTip.visible: hovered
        ToolTip.delay: 400
        ToolTip.text: root.controller.trKey("用当前照片显示每种外观的效果")

        Accessible.role: Accessible.CheckBox
        Accessible.name: root.controller.trKey("实时预览")
        Accessible.description: root.controller.trKey("用当前照片显示每种外观的效果")
        Accessible.checkable: true
        Accessible.checked: toggleBtn.isOn

        contentItem: Item {
            EditorIcon {
                anchors.centerIn: parent
                width: 13
                height: 13
                kind: "Photo"
                color: toggleBtn.isOn ? "#f2ce48" : "#b1b1bc"
            }
        }
        background: Rectangle {
            radius: 4
            color: toggleBtn.down
                   ? "#515662"
                   : (toggleBtn.isOn
                      ? "#34332d"
                      : (toggleBtn.hovered ? "#41454d" : "transparent"))
            border.width: toggleBtn.isOn ? 1 : 0
            border.color: toggleBtn.isOn ? "#8cf2ce48" : "transparent"
        }
    }

    // Master Recipes (14)
    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Button {
            Layout.fillWidth: true
            implicitHeight: 24
            padding: 0
            focusPolicy: Qt.NoFocus
            onClicked: root.recipesExpanded = !root.recipesExpanded
            contentItem: Text {
                text: root.controller.trKey("大师配方") + " (" + root.controller.masterRecipes.length + ")"
                color: "#b1b1bc"
                font.pixelSize: 11
                font.weight: Font.DemiBold
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
            }
            background: Rectangle { color: "transparent" }
        }

        LivePreviewToggleButton {
            objectName: "recipesLivePreviewToggle"
        }

        Button {
            implicitWidth: 22
            implicitHeight: 22
            padding: 0
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            onClicked: root.recipesExpanded = !root.recipesExpanded
            contentItem: Item {
                EditorIcon {
                    anchors.centerIn: parent
                    width: 12
                    height: 12
                    kind: "ChevronDown"
                    rotation: root.recipesExpanded ? 0 : -90
                    color: "#b1b1bc"
                }
            }
            background: Rectangle {
                radius: 4
                color: parent.hovered ? "#41454d" : "transparent"
            }
        }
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
            id: masterRecipeRepeater
            model: root.controller.masterRecipes
            onCountChanged: root.scheduleVisibilitySync()

            delegate: Button {
                id: recipeButton
                required property var modelData
                readonly property string lookPreviewId: modelData.id || ""
                readonly property bool isActive: root.controller.lookKind === "recipe" && root.controller.lookId === modelData.id

                objectName: "masterRecipeRow_" + lookPreviewId
                Layout.fillWidth: true
                implicitHeight: root.previewMetrics.recipePreviewHeight + 10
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
                        Layout.preferredWidth: root.previewMetrics.recipePreviewWidth
                        Layout.preferredHeight: root.previewMetrics.recipePreviewHeight
                        radius: root.previewMetrics.recipeCornerRadius
                        color: "#1c1c1e"
                        clip: true

                        LookPreviewImageItem {
                            id: recipeLivePreview
                            objectName: "masterRecipeLivePreview_" + recipeButton.lookPreviewId
                            anchors.fill: parent
                            controller: root.controller.lookPreviews
                            domain: "recipe"
                            itemId: recipeButton.lookPreviewId
                            cornerRadius: root.previewMetrics.recipeCornerRadius
                            visible: hasPreview
                        }

                        Image {
                            anchors.centerIn: parent
                            width: root.previewMetrics.recipeFallbackSize
                            height: root.previewMetrics.recipeFallbackSize
                            source: modelData.artworkUrl || ""
                            fillMode: Image.PreserveAspectFit
                            visible: !recipeLivePreview.hasPreview && source.toString().length > 0
                            asynchronous: true
                            sourceSize.width: root.previewMetrics.recipeFallbackSize * 2
                            sourceSize.height: root.previewMetrics.recipeFallbackSize * 2
                        }

                        EditorIcon {
                            anchors.centerIn: parent
                            width: 16
                            height: 16
                            kind: "Film"
                            visible: !recipeLivePreview.hasPreview && !(modelData.artworkUrl && modelData.artworkUrl.length > 0)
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
    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Button {
            Layout.fillWidth: true
            implicitHeight: 24
            padding: 0
            focusPolicy: Qt.NoFocus
            onClicked: root.bundledExpanded = !root.bundledExpanded
            contentItem: Text {
                text: root.controller.trKey("内置外观") + " (" + root.controller.bundledLooks.length + ")"
                color: "#b1b1bc"
                font.pixelSize: 11
                font.weight: Font.DemiBold
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
            }
            background: Rectangle { color: "transparent" }
        }

        LivePreviewToggleButton {
            objectName: "bundledLivePreviewToggle"
        }

        Button {
            implicitWidth: 22
            implicitHeight: 22
            padding: 0
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            onClicked: root.bundledExpanded = !root.bundledExpanded
            contentItem: Item {
                EditorIcon {
                    anchors.centerIn: parent
                    width: 12
                    height: 12
                    kind: "ChevronDown"
                    rotation: root.bundledExpanded ? 0 : -90
                    color: "#b1b1bc"
                }
            }
            background: Rectangle {
                radius: 4
                color: parent.hovered ? "#41454d" : "transparent"
            }
        }
    }

    GridLayout {
        id: bundledLooksGrid
        Layout.fillWidth: true
        visible: root.bundledExpanded
        columns: 2
        columnSpacing: 6
        rowSpacing: 6

        Repeater {
            id: bundledLookRepeater
            model: root.controller.bundledLooks
            onCountChanged: root.scheduleVisibilitySync()

            delegate: Button {
                id: bundledButton
                required property var modelData
                readonly property string lookPreviewId: modelData.id || ""
                readonly property bool isActive: root.controller.lookKind === "builtin" && root.controller.lookId === modelData.id

                objectName: "bundledLookCard_" + lookPreviewId
                Layout.fillWidth: true
                implicitHeight: root.bundledPreviewHeight + root.previewMetrics.bundledCardPadding * 2 + root.previewMetrics.bundledCardLabelAreaHeight
                padding: root.previewMetrics.bundledCardPadding
                enabled: root.controller.hasPhoto && Boolean(modelData.available)
                hoverEnabled: true
                focusPolicy: Qt.NoFocus
                onClicked: root.controller.applyBundledLook(modelData.id)

                contentItem: ColumnLayout {
                    spacing: 4

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: root.bundledPreviewHeight
                        radius: root.previewMetrics.bundledCornerRadius
                        color: "#1c1c1e"
                        clip: true

                        LookPreviewImageItem {
                            id: bundledLivePreview
                            objectName: "bundledLookLivePreview_" + bundledButton.lookPreviewId
                            anchors.fill: parent
                            controller: root.controller.lookPreviews
                            domain: "builtin"
                            itemId: bundledButton.lookPreviewId
                            cornerRadius: root.previewMetrics.bundledCornerRadius
                            visible: hasPreview
                        }

                        Image {
                            anchors.centerIn: parent
                            width: Math.min(parent.width, root.previewMetrics.bundledFallbackArtworkSize)
                            height: Math.min(parent.height, root.previewMetrics.bundledFallbackArtworkSize)
                            source: modelData.artworkUrl || ""
                            fillMode: Image.PreserveAspectFit
                            visible: !bundledLivePreview.hasPreview && source.toString().length > 0
                            asynchronous: true
                            sourceSize.width: root.previewMetrics.bundledFallbackArtworkSize * 2
                            sourceSize.height: root.previewMetrics.bundledFallbackArtworkSize * 2
                        }

                        EditorIcon {
                            anchors.centerIn: parent
                            width: root.previewMetrics.bundledFallbackIconSize
                            height: root.previewMetrics.bundledFallbackIconSize
                            kind: "Film"
                            visible: !bundledLivePreview.hasPreview && !(modelData.artworkUrl && modelData.artworkUrl.length > 0)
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
