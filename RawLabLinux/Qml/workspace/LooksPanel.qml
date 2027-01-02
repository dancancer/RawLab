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

    // 小图不拉伸，它们的宽度就是面板的最小宽度。只按面板自己的宽度算，面板被长文字撑宽或窗口变窄以后就再也缩不回来，
    // 所以不能超过外层给的宽度。
    readonly property real gridAvailableWidth: Math.max(
        previewMetrics.columns * 48 + previewMetrics.columnSpacing * (previewMetrics.columns - 1),
        root.parent ? Math.min(root.width, root.parent.width) : root.width
    )
    // 布局会把每格的宽度向上取整，不先去掉小数，三格加起来就比面板宽 2 像素。
    readonly property real tileWidth: Math.floor((gridAvailableWidth - previewMetrics.columnSpacing * (previewMetrics.columns - 1)) / previewMetrics.columns)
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
        if (searchPreviewDebounceTimer.running) return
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
        const filteredCatalog = []
        if (controller.lookBrowser) {
            if (controller.lookBrowser.showNeutral) {
                filteredCatalog.push(root.neutralPreviewId)
            }
            const fIds = controller.lookBrowser.filteredBundledLookIds || []
            for (let i = 0; i < fIds.length; ++i) filteredCatalog.push(fIds[i])
            controller.lookPreviews.setFilteredBundledLookIds(filteredCatalog)
        }
        controller.lookPreviews.setVisibleMasterRecipeIds(collectVisible(masterRecipeRepeater, root.recipesExpanded, null))
        const neutralCandidate = (neutralLookButton && neutralLookButton.visible) ? neutralLookButton : null
        controller.lookPreviews.setVisibleBundledLookIds(collectVisible(bundledLookRepeater, root.bundledExpanded, neutralCandidate))
    }

    function scheduleVisibilitySync() {
        if (searchPreviewDebounceTimer.running) return
        Qt.callLater(updateVisiblePreviewItems)
    }

    function scheduleSearchPreviewSync() {
        if (controller && controller.lookPreviews) {
            controller.lookPreviews.pauseBundledPreviewsForFilter()
        }
        searchPreviewDebounceTimer.restart()
    }

    Timer {
        id: searchPreviewDebounceTimer
        interval: (root.controller && root.controller.lookPreviews)
            ? Math.max(10, root.controller.lookPreviews.refreshDebounceMs)
            : 200
        repeat: false
        onTriggered: root.updateVisiblePreviewItems()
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
    Connections {
        target: root.controller ? root.controller.lookBrowser : null
        function onStateChanged() {
            if (lookCategoryCombo.currentIndex !== root.controller.lookBrowser.categoryIndex) {
                lookCategoryCombo.currentIndex = root.controller.lookBrowser.categoryIndex
            }
            if (lookSearchField.text !== root.controller.lookBrowser.searchQuery) {
                lookSearchField.text = root.controller.lookBrowser.searchQuery
            }
            root.scheduleVisibilitySync()
        }
    }

    spacing: 0

    // Look strength slider (0..200%)
    ParameterRow {
        objectName: "lookStrengthSliderRow"
        Layout.fillWidth: true
        Layout.bottomMargin: 8
        enabled: root.controller.hasPhoto && root.controller.lookKind !== "neutral"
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
        Layout.bottomMargin: 8
        implicitHeight: lutNoticeText.implicitHeight + 12
        radius: Theme.radiusSmall
        color: Theme.dangerBg
        border.width: 1
        border.color: Theme.dangerBorder

        Text {
            id: lutNoticeText
            anchors.fill: parent
            anchors.margins: 6
            text: root.controller.trKey("内置 LUT 资源未就绪")
            color: Theme.danger
            font.pixelSize: Theme.captionSize
            wrapMode: Text.WordWrap
        }
    }

    // 大师配方与胶片标题行右侧共用的“实时预览”同步开关按钮。
    component LivePreviewToggleButton: Button {
        id: toggleBtn
        readonly property bool isOn: Boolean(root.controller.lookPreviews && root.controller.lookPreviews.livePreviewsEnabled)
        implicitWidth: 24
        implicitHeight: 24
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
                color: toggleBtn.isOn ? Theme.accent : Theme.muted
            }
        }
        background: Rectangle {
            radius: Theme.radiusSmall
            color: toggleBtn.down
                   ? Theme.pressedSurface
                   : (toggleBtn.isOn
                      ? Theme.selectedSurface
                      : (toggleBtn.hovered ? Theme.hoverSurface : "transparent"))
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

        Layout.fillWidth: false
        Layout.preferredWidth: root.tileWidth
        Layout.maximumWidth: root.tileWidth
        Layout.minimumWidth: 0
        Layout.fillHeight: true
        Layout.alignment: Qt.AlignLeft | Qt.AlignTop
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
                    color: tileBtn.isActive ? Theme.accent : Theme.muted
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                Text {
                    Layout.fillWidth: true
                    text: tileBtn.titleText
                    color: tileBtn.isActive ? Theme.accent : Theme.foreground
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
                    color: tileBtn.isActive ? Theme.accent : Theme.muted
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
                   ? Theme.pressedSurface
                   : (tileBtn.isActive
                      ? Theme.selectedSurface
                      : (tileBtn.hovered ? Theme.hoverSurface : "transparent"))
            border.width: tileBtn.isActive ? 1 : 0
            border.color: tileBtn.isActive ? Theme.accent : "transparent"
        }
    }

    // 胶片（按 Mac 顺序排在大师配方之前）
    CollapsibleSection {
        Layout.fillWidth: true
        headerObjectName: "filmSectionHeaderButton"
        title: root.controller.trKey("胶片")
        expanded: root.bundledExpanded
        modified: root.controller.lookKind === "builtin"
        contentSpacing: 6
        onToggled: function(nextExpanded) { root.bundledExpanded = nextExpanded }
        headerTrailing: LivePreviewToggleButton {
            objectName: "bundledLivePreviewToggle"
        }

        // 外观分类筛选下拉与搜索框（顺序、文案与空状态对齐 Mac FilmDock / LookBrowser）
        DarkComboBox {
            id: lookCategoryCombo
            objectName: "lookCategoryCombo"
            Layout.fillWidth: true
            compact: true
            model: {
                const cats = (root.controller && root.controller.lookBrowser)
                    ? root.controller.lookBrowser.categories
                    : []
                const titles = []
                for (let i = 0; i < cats.length; ++i) titles.push(cats[i].title)
                return titles
            }
            currentIndex: (root.controller && root.controller.lookBrowser)
                ? root.controller.lookBrowser.categoryIndex
                : 0
            Accessible.name: root.controller.trKey("外观分类")
            onActivated: function(index) {
                if (root.controller && root.controller.lookBrowser) {
                    root.controller.lookBrowser.setCategoryIndex(index)
                }
            }
        }

        TextField {
            id: lookSearchField
            objectName: "lookSearchField"
            Layout.fillWidth: true
            implicitHeight: Theme.compactHeight
            text: (root.controller && root.controller.lookBrowser)
                ? root.controller.lookBrowser.searchQuery
                : ""
            placeholderText: root.controller.trKey("搜索外观")
            placeholderTextColor: Theme.subtle
            color: Theme.foreground
            selectionColor: Theme.accent
            selectedTextColor: Theme.accentText
            font.pixelSize: Theme.captionSize
            leftPadding: 8
            rightPadding: text.length > 0 ? 26 : 8
            selectByMouse: true
            Accessible.name: root.controller.trKey("搜索外观")
            onTextEdited: {
                if (root.controller && root.controller.lookBrowser) {
                    root.scheduleSearchPreviewSync()
                    root.controller.lookBrowser.setSearchQuery(text)
                }
            }
            onAccepted: {
                focus = false
                root.focusFinished()
            }
            Keys.onEscapePressed: function(event) {
                focus = false
                root.focusFinished()
                event.accepted = true
            }
            background: Rectangle {
                radius: Theme.radiusControl
                color: Theme.inputSurface
                border.width: 1
                border.color: lookSearchField.activeFocus ? Theme.accent : Theme.outline
            }

            ToolbarIconButton {
                id: lookSearchClearButton
                objectName: "lookSearchClearButton"
                visible: lookSearchField.text.length > 0
                anchors.right: parent.right
                anchors.rightMargin: 2
                anchors.verticalCenter: parent.verticalCenter
                implicitWidth: 22
                implicitHeight: 22
                iconKind: "Dismiss"
                iconSize: 11
                tooltipText: root.controller.trKey("清除搜索")
                Accessible.name: root.controller.trKey("清除搜索")
                onClicked: {
                    if (root.controller && root.controller.lookBrowser) {
                        searchPreviewDebounceTimer.stop()
                        root.controller.lookBrowser.clearSearch()
                        root.scheduleVisibilitySync()
                    }
                }
            }
        }

        ColumnLayout {
            id: looksEmptyState
            objectName: "looksEmptyState"
            readonly property bool noMatches: Boolean(
                root.controller && root.controller.lookBrowser &&
                root.controller.lookBrowser.filteredBundledLooks.length === 0 &&
                !root.controller.lookBrowser.showNeutral
            )
            visible: noMatches
            Layout.fillWidth: true
            Layout.topMargin: 8
            Layout.bottomMargin: 8
            spacing: 8

            Text {
                objectName: "looksEmptyMessage"
                Layout.fillWidth: true
                text: root.controller.trKey("没有匹配的外观")
                color: Theme.muted
                font.pixelSize: Theme.captionSize
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
            }

            FlatButton {
                objectName: "looksEmptyResetButton"
                Layout.alignment: Qt.AlignHCenter
                compact: true
                text: root.controller.trKey(
                    (root.controller && root.controller.lookBrowser && root.controller.lookBrowser.searchQuery.length > 0)
                        ? "清除搜索"
                        : "全部外观"
                )
                onClicked: {
                    if (root.controller && root.controller.lookBrowser) {
                        searchPreviewDebounceTimer.stop()
                        root.controller.lookBrowser.clearSearchOrCategory()
                        root.scheduleVisibilitySync()
                    }
                }
            }
        }

        GridLayout {
            id: bundledLooksGrid
            objectName: "bundledLooksGrid"
            visible: !looksEmptyState.noMatches
            Layout.fillWidth: true
            columns: root.previewMetrics.columns
            columnSpacing: root.previewMetrics.columnSpacing
            rowSpacing: root.previewMetrics.rowSpacing

            LookGridTile {
                id: neutralLookButton
                objectName: "neutralLookButton"
                visible: !root.controller || !root.controller.lookBrowser || root.controller.lookBrowser.showNeutral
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
                model: (root.controller && root.controller.lookBrowser)
                    ? root.controller.lookBrowser.filteredBundledLooks
                    : root.controller.bundledLooks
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
    }

    // 大师配方
    CollapsibleSection {
        Layout.fillWidth: true
        headerObjectName: "masterRecipesSectionHeader"
        title: root.controller.trKey("大师配方")
        expanded: root.recipesExpanded
        modified: root.controller.lookKind === "recipe"
        contentSpacing: 7
        onToggled: function(nextExpanded) { root.recipesExpanded = nextExpanded }
        headerTrailing: LivePreviewToggleButton {
            objectName: "recipesLivePreviewToggle"
        }

        FlatButton {
            objectName: "applyRecipeFromOriginalButton"
            Layout.fillWidth: true
            compact: true
            enabled: root.controller.hasPhoto && root.controller.canApplyRecipeFromOriginal
            text: root.controller.trKey("从原片套用")
            tooltipText: root.controller.trKey("把曝光、色温、色调、高光和阴影恢复到原片，再套用当前配方")
            onClicked: root.controller.applyCurrentRecipeFromOriginal()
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

    // 光学暗房（Analog Darkroom）
    CollapsibleSection {
        Layout.fillWidth: true
        visible: root.controller.analogAvailable
        headerObjectName: "analogDarkroomSectionHeader"
        title: root.controller.trKey("光学暗房")
        expanded: true
        modified: Boolean((root.controller.analogDiffusion && root.controller.analogDiffusion.enabled) ||
                          (root.controller.analogFilm && root.controller.analogFilm.enabled))

        AnalogPanel {
            Layout.fillWidth: true
            controller: root.controller
        }
    }

    // 用户预设（按 Mac 放在底部，“保存预设”改为普通扁平按钮）
    UserPresetsSection {
        Layout.fillWidth: true
        controller: root.controller
        onSavePresetRequested: root.savePresetRequested()
        onFocusFinished: root.focusFinished()
    }
}
