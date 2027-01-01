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

    // 三列网格与小图尺寸集中定义，与 Mac/Windows 的 RecipeCard / LookTileLayout 对齐。
    readonly property QtObject previewMetrics: QtObject {
        readonly property int columns: 3
        readonly property int columnSpacing: 5
        readonly property int rowSpacing: 7
        readonly property int cardPadding: 4
        readonly property int cardCornerRadius: 5
        readonly property real aspectRatio: 4.0 / 3.0
        readonly property int previewCornerRadius: 3
        readonly property int fallbackArtworkSize: 46
        readonly property int fallbackIconSize: 28
        readonly property int titleFontSize: 11
        readonly property int subtitleFontSize: 10
    }

    readonly property real gridAvailableWidth: Math.max(
        previewMetrics.columns * 48 + previewMetrics.columnSpacing * (previewMetrics.columns - 1),
        root.width
    )
    readonly property real tileWidth: (gridAvailableWidth - previewMetrics.columnSpacing * (previewMetrics.columns - 1)) / previewMetrics.columns
    readonly property real tilePreviewWidth: Math.max(32, tileWidth - previewMetrics.cardPadding * 2)
    readonly property real tilePreviewHeight: Math.round(tilePreviewWidth / previewMetrics.aspectRatio)
    readonly property string neutralPreviewId: (controller && controller.lookPreviews)
        ? controller.lookPreviews.neutralBundledLookId
        : "__neutral__"

    signal savePresetRequested()
    signal focusFinished()

    function isItemVisibleInViewport(item, vp, vpHeight) {
        if (!item || !item.visible || item.height <= 0) return false
        if (!vp) return true
        if (vpHeight <= 0) return false
        const topLeft = item.mapToItem(vp, 0, 0)
        const bottom = topLeft.y + item.height
        return bottom > 0 && topLeft.y < vpHeight
    }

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
        function collectVisible(repeater, expanded, extraItem) {
            if (!expanded) return []
            if (vp && vpHeight <= 0) return []
            const ids = []
            if (extraItem && root.isItemVisibleInViewport(extraItem, vp, vpHeight)) {
                const extraId = extraItem.lookPreviewId
                if (extraId && extraId.length > 0) ids.push(extraId)
            }
            if (!repeater) return ids
            for (let i = 0; i < repeater.count; ++i) {
                const item = repeater.itemAt(i)
                if (!root.isItemVisibleInViewport(item, vp, vpHeight)) continue
                const id = item.lookPreviewId
                if (id && id.length > 0) ids.push(id)
            }
            return ids
        }
        controller.lookPreviews.setVisibleMasterRecipeIds(collectVisible(masterRecipeRepeater, root.recipesExpanded, null))
        controller.lookPreviews.setVisibleBundledLookIds(collectVisible(bundledLookRepeater, root.bundledExpanded, neutralLookButton))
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

    // 大师配方与胶片标题行右侧共用的“实时预览”同步开关按钮。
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

    // 胶片与大师配方共用的三列网格卡片：未选中无边框无底色，选中时暗黄底色+黄色圆角框，内容顶端对齐。
    component LookGridTile: Button {
        id: tileBtn
        property string previewDomain: "builtin"
        property string lookPreviewId: ""
        property string livePreviewObjectName: ""
        property bool showLivePreview: true
        property bool isActive: false
        property string titleText: ""
        property string subtitleText: ""
        property string artworkUrl: ""
        property string fallbackIconKind: "Film"
        property string tooltipText: ""

        Layout.fillWidth: true
        Layout.preferredWidth: root.tileWidth
        Layout.minimumWidth: 0
        Layout.fillHeight: true
        Layout.alignment: Qt.AlignTop
        padding: root.previewMetrics.cardPadding
        leftPadding: root.previewMetrics.cardPadding
        rightPadding: root.previewMetrics.cardPadding
        topPadding: root.previewMetrics.cardPadding
        bottomPadding: root.previewMetrics.cardPadding
        hoverEnabled: true
        focusPolicy: Qt.NoFocus
        opacity: enabled ? 1.0 : 0.45

        ToolTip.visible: hovered && tooltipText.length > 0
        ToolTip.delay: 500
        ToolTip.text: tooltipText

        Accessible.role: Accessible.Button
        Accessible.name: subtitleText.length > 0 ? (titleText + ", " + subtitleText) : titleText
        Accessible.checked: tileBtn.isActive

        contentItem: ColumnLayout {
            spacing: 5

            // 固定 4:3 预览槽，透明底，出图前后高度严格不变。
            Item {
                id: previewSlot
                Layout.fillWidth: true
                Layout.preferredHeight: Math.round(Math.max(32, width > 0 ? width : root.tilePreviewWidth) / root.previewMetrics.aspectRatio)
                clip: true

                LookPreviewImageItem {
                    id: tileLivePreview
                    objectName: tileBtn.livePreviewObjectName
                    anchors.fill: parent
                    controller: tileBtn.showLivePreview ? root.controller.lookPreviews : null
                    domain: tileBtn.previewDomain
                    itemId: tileBtn.showLivePreview ? tileBtn.lookPreviewId : ""
                    cornerRadius: root.previewMetrics.previewCornerRadius
                    visible: tileBtn.showLivePreview && hasPreview
                }

                Image {
                    anchors.centerIn: parent
                    width: Math.min(parent.width, parent.height, root.previewMetrics.fallbackArtworkSize)
                    height: Math.min(parent.width, parent.height, root.previewMetrics.fallbackArtworkSize)
                    source: tileBtn.artworkUrl
                    fillMode: Image.PreserveAspectFit
                    visible: !tileLivePreview.visible && tileBtn.artworkUrl.length > 0
                    asynchronous: true
                    sourceSize.width: root.previewMetrics.fallbackArtworkSize * 2
                    sourceSize.height: root.previewMetrics.fallbackArtworkSize * 2
                }

                EditorIcon {
                    anchors.centerIn: parent
                    width: Math.min(parent.width, parent.height, root.previewMetrics.fallbackIconSize)
                    height: Math.min(parent.width, parent.height, root.previewMetrics.fallbackIconSize)
                    kind: tileBtn.fallbackIconKind
                    visible: !tileLivePreview.visible && tileBtn.artworkUrl.length === 0
                    color: tileBtn.isActive ? "#f2ce48" : "#b1b1bc"
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                Text {
                    Layout.fillWidth: true
                    text: tileBtn.titleText
                    color: tileBtn.isActive ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: root.previewMetrics.titleFontSize
                    font.weight: tileBtn.isActive ? Font.DemiBold : Font.Normal
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                }

                Text {
                    visible: tileBtn.subtitleText.length > 0
                    Layout.fillWidth: true
                    text: tileBtn.subtitleText
                    color: tileBtn.isActive ? "#f2ce48" : "#b1b1bc"
                    font.pixelSize: root.previewMetrics.subtitleFontSize
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                }
            }

            // 吃掉同一行内多出的垂直空间，使单行标题与双行标题的格子都顶端对齐且同排等高。
            Item {
                Layout.fillHeight: true
            }
        }

        background: Rectangle {
            radius: root.previewMetrics.cardCornerRadius
            color: tileBtn.down
                   ? "#515662"
                   : (tileBtn.isActive
                      ? "#34332d"
                      : (tileBtn.hovered ? "#41454d" : "transparent"))
            border.width: tileBtn.isActive ? 1 : 0
            border.color: tileBtn.isActive ? "#f2ce48" : "transparent"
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
        spacing: 7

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

        GridLayout {
            id: masterRecipesGrid
            objectName: "masterRecipesGrid"
            Layout.fillWidth: true
            columns: root.previewMetrics.columns
            columnSpacing: root.previewMetrics.columnSpacing
            rowSpacing: root.previewMetrics.rowSpacing

            LookGridTile {
                id: noMasterRecipeButton
                objectName: "noMasterRecipeButton"
                showLivePreview: false
                isActive: root.controller.lookKind !== "recipe"
                enabled: root.controller.hasPhoto
                titleText: root.controller.trKey("无配方")
                subtitleText: root.controller.trKey("中性直出")
                fallbackIconKind: "Neutral"
                tooltipText: root.controller.trKey("中性直出")
                onClicked: {
                    if (root.controller.lookKind === "recipe") {
                        root.controller.setNeutralLook()
                    }
                }
            }

            Repeater {
                id: masterRecipeRepeater
                model: root.controller.masterRecipes
                onCountChanged: root.scheduleVisibilitySync()

                delegate: LookGridTile {
                    required property var modelData
                    objectName: "masterRecipeRow_" + lookPreviewId
                    previewDomain: "recipe"
                    lookPreviewId: modelData.id || ""
                    livePreviewObjectName: "masterRecipeLivePreview_" + lookPreviewId
                    showLivePreview: true
                    isActive: root.controller.lookKind === "recipe" && root.controller.lookId === modelData.id
                    enabled: root.controller.hasPhoto && Boolean(modelData.available)
                    titleText: modelData.name || ""
                    subtitleText: modelData.subtitle || ""
                    artworkUrl: modelData.artworkUrl || ""
                    fallbackIconKind: "Photo"
                    tooltipText: modelData.summary ? ((modelData.name || "") + " · " + modelData.summary) : (modelData.name || "")
                    onClicked: root.controller.applyMasterRecipe(modelData.id)
                }
            }
        }
    }

    // 胶片（原内置外观，24 款 + 第一格中性）
    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Button {
            objectName: "filmSectionHeaderButton"
            Layout.fillWidth: true
            implicitHeight: 24
            padding: 0
            focusPolicy: Qt.NoFocus
            onClicked: root.bundledExpanded = !root.bundledExpanded
            contentItem: Text {
                text: root.controller.trKey("胶片")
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
        objectName: "bundledLooksGrid"
        Layout.fillWidth: true
        visible: root.bundledExpanded
        columns: root.previewMetrics.columns
        columnSpacing: root.previewMetrics.columnSpacing
        rowSpacing: root.previewMetrics.rowSpacing

        LookGridTile {
            id: neutralLookButton
            objectName: "neutralLookButton"
            previewDomain: "builtin"
            lookPreviewId: root.neutralPreviewId
            livePreviewObjectName: "bundledLookLivePreview_" + root.neutralPreviewId
            showLivePreview: true
            isActive: root.controller.lookKind === "neutral"
            enabled: root.controller.hasPhoto
            titleText: root.controller.trKey("中性")
            fallbackIconKind: "Neutral"
            tooltipText: root.controller.trKey("中性")
            onClicked: root.controller.setNeutralLook()
        }

        Repeater {
            id: bundledLookRepeater
            model: root.controller.bundledLooks
            onCountChanged: root.scheduleVisibilitySync()

            delegate: LookGridTile {
                required property var modelData
                objectName: "bundledLookCard_" + lookPreviewId
                previewDomain: "builtin"
                lookPreviewId: modelData.id || ""
                livePreviewObjectName: "bundledLookLivePreview_" + lookPreviewId
                showLivePreview: true
                isActive: root.controller.lookKind === "builtin" && root.controller.lookId === modelData.id
                enabled: root.controller.hasPhoto && Boolean(modelData.available)
                titleText: modelData.name || ""
                artworkUrl: modelData.artworkUrl || ""
                fallbackIconKind: "Film"
                tooltipText: modelData.name || ""
                onClicked: root.controller.applyBundledLook(modelData.id)
            }
        }
    }

    AnalogPanel {
        Layout.fillWidth: true
        controller: root.controller
    }
}
