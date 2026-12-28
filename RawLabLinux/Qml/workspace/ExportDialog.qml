import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "exportDialog"

    required property var controller
    property int exportFormat: 0         // 0 = JPEG, 1 = 16-bit TIFF
    property int colorSpace: 0           // 0 = sRGB, 1 = Display P3, 2 = Adobe RGB, 3 = ProPhoto RGB
    property int jpegQuality: 92
    property int tiffCompression: 0      // 0 = Deflate, 1 = LZW
    property bool limitLongEdge: false
    property int longEdgePx: 2048
    property int outputSharpening: 0     // 0 = Off, 1 = Low, 2 = Standard, 3 = High
    property bool includeLocation: false
    property bool includeSerials: false
    property string outputPath: ""
    property string estimatedSizeText: "—"

    FontMetrics {
        id: labelMetrics
        font.pixelSize: 12
    }

    // 按当前语言最长左侧标签计算列宽，避免长译文压到右侧控件。
    readonly property real labelWidth: {
        const keys = ["格式", "色彩空间", "照片质量", "预计大小", "TIFF 压缩", "尺寸", "输出锐化", "位置与隐私", "输出路径"]
        let w = 88
        for (let i = 0; i < keys.length; ++i) {
            w = Math.max(w, Math.ceil(labelMetrics.advanceWidth(root.controller.trKey(keys[i]))) + 8)
        }
        return w
    }

    width: Math.max(480, Math.ceil(labelWidth) + 420)
    modal: true
    focus: true
    padding: 18
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    function prepareForOpen() {
        outputPath = root.controller.defaultExportPath(exportFormat)
        refreshEstimate()
    }

    function updateExtensionForFormat() {
        if (outputPath.length === 0) {
            outputPath = root.controller.defaultExportPath(exportFormat)
            return
        }
        const ext = exportFormat === 1 ? ".tif" : ".jpg"
        const replaced = outputPath.replace(/\.(jpg|jpeg|tif|tiff)$/i, ext)
        outputPath = replaced.endsWith(ext) ? replaced : (replaced + ext)
    }

    function refreshEstimate() {
        if (exportFormat !== 0 || !root.controller.hasPhoto) {
            estimatedSizeText = "—"
            return
        }
        const res = root.controller.estimateJpegSize(
            jpegQuality,
            colorSpace,
            limitLongEdge ? longEdgePx : 0
        )
        estimatedSizeText = (res && res.formattedText) ? res.formattedText : "—"
    }

    onOpened: prepareForOpen()

    FileDialog {
        id: saveFileDialog
        fileMode: FileDialog.SaveFile
        title: root.controller.trKey("导出照片")
        nameFilters: root.exportFormat === 1
            ? ["16-bit TIFF (*.tif *.tiff)", "All Files (*)"]
            : ["JPEG (*.jpg *.jpeg)", "All Files (*)"]
        onAccepted: {
            const p = selectedFile.toString().replace(/^file:\/\//, "")
            if (p.length > 0) {
                root.outputPath = decodeURIComponent(p)
            }
        }
    }

    background: Rectangle {
        color: "#292c32"
        border.width: 1
        border.color: "#444449"
        radius: 6
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("导出照片")
                color: "#eeeef2"
                font.pixelSize: 15
                font.weight: Font.DemiBold
            }
            Text {
                text: root.controller.fileName
                color: "#b1b1bc"
                font.family: "monospace"
                font.pixelSize: 11
                elide: Text.ElideMiddle
                Layout.maximumWidth: 220
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: "#444449"
        }

        // Format selector: JPEG vs 16-bit TIFF
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                text: root.controller.trKey("格式")
                color: "#b1b1bc"
                font.pixelSize: 12
            }
            Button {
                objectName: "exportFormatJpegBtn"
                Layout.fillWidth: true
                implicitHeight: 28
                focusPolicy: Qt.ClickFocus
                readonly property bool selected: root.exportFormat === 0
                onClicked: {
                    root.exportFormat = 0
                    root.updateExtensionForFormat()
                    root.refreshEstimate()
                }
                contentItem: Text {
                    text: "JPEG"
                    color: parent.selected ? "#252110" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: parent.selected ? Font.DemiBold : Font.Medium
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
                objectName: "exportFormatTiffBtn"
                Layout.fillWidth: true
                implicitHeight: 28
                focusPolicy: Qt.ClickFocus
                readonly property bool selected: root.exportFormat === 1
                onClicked: {
                    root.exportFormat = 1
                    root.updateExtensionForFormat()
                    root.refreshEstimate()
                }
                contentItem: Text {
                    text: root.controller.trKey("16-bit TIFF")
                    color: parent.selected ? "#252110" : "#eeeef2"
                    font.pixelSize: 12
                    font.weight: parent.selected ? Font.DemiBold : Font.Medium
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

        // Color Space selector
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                text: root.controller.trKey("色彩空间")
                color: "#b1b1bc"
                font.pixelSize: 12
            }
            ComboBox {
                id: colorSpaceCombo
                objectName: "exportColorSpaceCombo"
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                focusPolicy: Qt.ClickFocus
                model: ["sRGB", "Display P3", "Adobe RGB (1998)", "ProPhoto RGB"]
                currentIndex: root.colorSpace
                onActivated: function(index) {
                    root.colorSpace = index
                    root.refreshEstimate()
                }
                contentItem: Text {
                    leftPadding: 8
                    rightPadding: 22
                    text: colorSpaceCombo.displayText
                    color: "#eeeef2"
                    font.pixelSize: 12
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 4
                    color: "#212124"
                    border.width: 1
                    border.color: colorSpaceCombo.popup.visible ? "#f2ce48" : "#444449"
                }
                delegate: ItemDelegate {
                    width: Math.max(0, colorSpaceCombo.width - 8)
                    height: 28
                    highlighted: colorSpaceCombo.highlightedIndex === index
                    contentItem: Text {
                        text: modelData
                        color: highlighted ? "#f2ce48" : "#eeeef2"
                        font.pixelSize: 12
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        color: highlighted ? "#41454d" : "transparent"
                    }
                }
                popup: Popup {
                    y: colorSpaceCombo.height + 2
                    width: colorSpaceCombo.width
                    padding: 4
                    contentItem: ListView {
                        clip: true
                        implicitHeight: contentHeight
                        model: colorSpaceCombo.popup.visible ? colorSpaceCombo.delegateModel : null
                        currentIndex: colorSpaceCombo.highlightedIndex
                    }
                    background: Rectangle {
                        radius: 5
                        color: "#292c32"
                        border.width: 1
                        border.color: "#444449"
                    }
                }
            }
        }

        // JPEG quality + live size estimate
        ColumnLayout {
            Layout.fillWidth: true
            visible: root.exportFormat === 0
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text {
                    Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                    text: root.controller.trKey("照片质量")
                    color: "#b1b1bc"
                    font.pixelSize: 12
                }
                Slider {
                    id: qualitySlider
                    Layout.fillWidth: true
                    implicitHeight: 20
                    from: 1
                    to: 100
                    stepSize: 1
                    value: root.jpegQuality
                    focusPolicy: Qt.ClickFocus
                    onMoved: {
                        root.jpegQuality = Math.round(value)
                        root.refreshEstimate()
                    }
                    background: Rectangle {
                        x: qualitySlider.leftPadding
                        y: qualitySlider.topPadding + (qualitySlider.availableHeight - height) / 2
                        width: qualitySlider.availableWidth
                        height: 3
                        radius: 1.5
                        color: "#3b3e47"
                        Rectangle {
                            width: qualitySlider.visualPosition * parent.width
                            height: parent.height
                            radius: 1.5
                            color: "#f2ce48"
                        }
                    }
                    handle: Rectangle {
                        x: qualitySlider.leftPadding + qualitySlider.visualPosition * (qualitySlider.availableWidth - width)
                        y: qualitySlider.topPadding + (qualitySlider.availableHeight - height) / 2
                        implicitWidth: 12
                        implicitHeight: 12
                        radius: 6
                        color: qualitySlider.pressed ? "#ffe37a" : "#f2ce48"
                        border.width: 1
                        border.color: "#1c1c1e"
                    }
                }
                Text {
                    Layout.preferredWidth: 36
                    text: root.jpegQuality.toString()
                    color: "#eeeef2"
                    font.family: "monospace"
                    font.pixelSize: 12
                    horizontalAlignment: Text.AlignRight
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text {
                    Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                    text: root.controller.trKey("预计大小")
                    color: "#b1b1bc"
                    font.pixelSize: 11
                }
                Text {
                    objectName: "exportEstimatedSizeLabel"
                    Layout.fillWidth: true
                    text: root.estimatedSizeText
                    color: "#f2ce48"
                    font.family: "monospace"
                    font.pixelSize: 11
                }
            }
        }

        // TIFF Compression
        RowLayout {
            Layout.fillWidth: true
            visible: root.exportFormat === 1
            spacing: 8
            Text {
                Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                text: root.controller.trKey("TIFF 压缩")
                color: "#b1b1bc"
                font.pixelSize: 12
            }
            Button {
                Layout.fillWidth: true
                implicitHeight: 26
                focusPolicy: Qt.ClickFocus
                readonly property bool selected: root.tiffCompression === 0
                onClicked: root.tiffCompression = 0
                contentItem: Text {
                    text: "Deflate"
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
                Layout.fillWidth: true
                implicitHeight: 26
                focusPolicy: Qt.ClickFocus
                readonly property bool selected: root.tiffCompression === 1
                onClicked: root.tiffCompression = 1
                contentItem: Text {
                    text: "LZW"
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

        // Dimensions (Native vs Limit Long Edge)
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                text: root.controller.trKey("尺寸")
                color: "#b1b1bc"
                font.pixelSize: 12
            }
            Button {
                Layout.fillWidth: true
                Layout.minimumWidth: implicitWidth
                implicitHeight: 26
                leftPadding: 8
                rightPadding: 8
                focusPolicy: Qt.ClickFocus
                readonly property bool selected: !root.limitLongEdge
                onClicked: {
                    root.limitLongEdge = false
                    root.refreshEstimate()
                }
                contentItem: Text {
                    text: root.controller.trKey("原始尺寸")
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
                Layout.fillWidth: true
                Layout.minimumWidth: implicitWidth
                implicitHeight: 26
                leftPadding: 8
                rightPadding: 8
                focusPolicy: Qt.ClickFocus
                readonly property bool selected: root.limitLongEdge
                onClicked: {
                    root.limitLongEdge = true
                    root.refreshEstimate()
                }
                contentItem: Text {
                    text: root.controller.trKey("限制长边")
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
            SpinBox {
                id: longEdgeSpin
                objectName: "exportLongEdgeSpin"
                visible: root.limitLongEdge
                Layout.preferredWidth: 114
                Layout.preferredHeight: 26
                from: 512; to: 65500; stepSize: 256; value: root.longEdgePx; editable: true
                onValueModified: { root.longEdgePx = value; root.refreshEstimate() }
                contentItem: TextInput {
                    z: 2; text: longEdgeSpin.textFromValue(longEdgeSpin.value, longEdgeSpin.locale)
                    font.family: "monospace"; font.pixelSize: 11; color: "#eeeef2"
                    selectionColor: "#f2ce48"; selectedTextColor: "#252110"
                    horizontalAlignment: Qt.AlignHCenter; verticalAlignment: Qt.AlignVCenter
                    readOnly: !longEdgeSpin.editable; validator: longEdgeSpin.validator; inputMethodHints: Qt.ImhFormattedNumbersOnly
                }
                up.indicator: Rectangle {
                    x: longEdgeSpin.width - width; height: parent.height; implicitWidth: 24; radius: 4
                    color: longEdgeSpin.up.pressed ? "#444752" : (longEdgeSpin.up.hovered ? "#343740" : "#25262b")
                    border.width: 1; border.color: "#444449"
                    Text { anchors.centerIn: parent; text: "+"; color: "#eeeef2"; font.pixelSize: 12 }
                }
                down.indicator: Rectangle {
                    x: 0; height: parent.height; implicitWidth: 24; radius: 4
                    color: longEdgeSpin.down.pressed ? "#444752" : (longEdgeSpin.down.hovered ? "#343740" : "#25262b")
                    border.width: 1; border.color: "#444449"
                    Text { anchors.centerIn: parent; text: "−"; color: "#eeeef2"; font.pixelSize: 12 }
                }
                background: Rectangle { radius: 4; color: "#212124"; border.width: 1; border.color: longEdgeSpin.activeFocus ? "#f2ce48" : "#444449" }
            }
        }

        // Output Sharpening
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                text: root.controller.trKey("输出锐化")
                color: "#b1b1bc"
                font.pixelSize: 12
            }
            ComboBox {
                id: sharpenCombo
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                focusPolicy: Qt.ClickFocus
                model: [
                    root.controller.trKey("关"),
                    root.controller.trKey("低"),
                    root.controller.trKey("标准"),
                    root.controller.trKey("高")
                ]
                currentIndex: root.outputSharpening
                onActivated: function(index) { root.outputSharpening = index }
                contentItem: Text {
                    leftPadding: 8
                    rightPadding: 22
                    text: sharpenCombo.displayText
                    color: "#eeeef2"
                    font.pixelSize: 12
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 4
                    color: "#212124"
                    border.width: 1
                    border.color: sharpenCombo.popup.visible ? "#f2ce48" : "#444449"
                }
                delegate: ItemDelegate {
                    width: Math.max(0, sharpenCombo.width - 8)
                    height: 28
                    highlighted: sharpenCombo.highlightedIndex === index
                    contentItem: Text {
                        text: modelData
                        color: highlighted ? "#f2ce48" : "#eeeef2"
                        font.pixelSize: 12
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        color: highlighted ? "#41454d" : "transparent"
                    }
                }
                popup: Popup {
                    y: sharpenCombo.height + 2
                    width: sharpenCombo.width
                    padding: 4
                    contentItem: ListView {
                        clip: true
                        implicitHeight: contentHeight
                        model: sharpenCombo.popup.visible ? sharpenCombo.delegateModel : null
                        currentIndex: sharpenCombo.highlightedIndex
                    }
                    background: Rectangle {
                        radius: 5
                        color: "#292c32"
                        border.width: 1
                        border.color: "#444449"
                    }
                }
            }
        }

        // Metadata Privacy (dark themed checkboxes; default off = privacy-safe)
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                text: root.controller.trKey("位置与隐私")
                color: "#b1b1bc"
                font.pixelSize: 12
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                CheckBox {
                    checked: root.includeLocation
                    focusPolicy: Qt.ClickFocus
                    onToggled: root.includeLocation = checked
                    text: root.controller.trKey("包含拍摄地点")
                    contentItem: Text {
                        leftPadding: 24
                        text: parent.text
                        color: "#eeeef2"
                        font.pixelSize: 11
                        verticalAlignment: Text.AlignVCenter
                    }
                    indicator: Rectangle {
                        implicitWidth: 16
                        implicitHeight: 16
                        y: (parent.height - height) / 2
                        radius: 3
                        color: parent.checked ? "#f2ce48" : "#212124"
                        border.width: 1
                        border.color: parent.checked ? "#f2ce48" : "#787882"
                        Text {
                            anchors.centerIn: parent
                            visible: parent.parent.checked
                            text: "✓"
                            color: "#252110"
                            font.pixelSize: 11
                            font.bold: true
                        }
                    }
                }
                CheckBox {
                    checked: root.includeSerials
                    focusPolicy: Qt.ClickFocus
                    onToggled: root.includeSerials = checked
                    text: root.controller.trKey("包含序列号")
                    contentItem: Text {
                        leftPadding: 24
                        text: parent.text
                        color: "#eeeef2"
                        font.pixelSize: 11
                        verticalAlignment: Text.AlignVCenter
                    }
                    indicator: Rectangle {
                        implicitWidth: 16
                        implicitHeight: 16
                        y: (parent.height - height) / 2
                        radius: 3
                        color: parent.checked ? "#f2ce48" : "#212124"
                        border.width: 1
                        border.color: parent.checked ? "#f2ce48" : "#787882"
                        Text {
                            anchors.centerIn: parent
                            visible: parent.parent.checked
                            text: "✓"
                            color: "#252110"
                            font.pixelSize: 11
                            font.bold: true
                        }
                    }
                }
            }
        }

        // Output destination path
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                text: root.controller.trKey("输出路径")
                color: "#b1b1bc"
                font.pixelSize: 12
            }
            TextField {
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                text: root.outputPath
                color: "#eeeef2"
                font.family: "monospace"
                font.pixelSize: 11
                onTextEdited: root.outputPath = text
                background: Rectangle {
                    radius: 4
                    color: "#212124"
                    border.width: 1
                    border.color: parent.activeFocus ? "#f2ce48" : "#444449"
                }
            }
            Button {
                implicitHeight: 28
                leftPadding: 10
                rightPadding: 10
                focusPolicy: Qt.ClickFocus
                text: root.controller.trKey("浏览") + "…"
                onClicked: saveFileDialog.open()
                contentItem: Text {
                    text: parent.text
                    color: "#eeeef2"
                    font.pixelSize: 11
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 4
                    color: parent.hovered ? "#3a3c43" : "#212124"
                    border.width: 1
                    border.color: "#444449"
                }
            }
        }

        // 照片要求 AI 而结果没就绪时不能导出，否则会静默导出另一种画面。
        ColumnLayout {
            objectName: "exportAiBlocked"
            visible: root.controller.ai.blocksOutput
            Layout.fillWidth: true
            spacing: 8
            Text {
                objectName: "exportAiBlockedText"
                Layout.fillWidth: true
                text: root.controller.trKey("请先完成此照片的 AI 降噪，再预览或导出。") + "\n" + root.controller.ai.photoStatusText
                color: "#ffb09b"
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }
            Flow {
                Layout.fillWidth: true
                spacing: 6
                AiActionButton {
                    objectName: "exportAiRetryButton"
                    primary: true
                    visible: root.controller.ai.canRetry
                    text: root.controller.trKey("重试")
                    onClicked: root.controller.ai.retry()
                }
                AiActionButton {
                    objectName: "exportAiTurnOffButton"
                    text: root.controller.trKey("关闭 AI 降噪")
                    onClicked: root.controller.ai.setEnabled(false)
                }
            }
        }

        // Export status feedback
        Text {
            visible: root.controller.exportStatusMessage.length > 0
            Layout.fillWidth: true
            text: root.controller.exportStatusMessage
            color: root.controller.exporting ? "#f2ce48" : "#b1b1bc"
            font.pixelSize: 11
            wrapMode: Text.Wrap
        }

        // Footer action buttons
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Item { Layout.fillWidth: true }
            Button {
                implicitHeight: 30
                leftPadding: 14
                rightPadding: 14
                focusPolicy: Qt.ClickFocus
                text: root.controller.trKey("取消")
                onClicked: root.close()
                contentItem: Text {
                    text: parent.text
                    color: "#eeeef2"
                    font.pixelSize: 12
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 4
                    color: parent.hovered ? "#3a3c43" : "#212124"
                    border.width: 1
                    border.color: "#444449"
                }
            }
            Button {
                objectName: "exportConfirmButton"
                implicitHeight: 30
                leftPadding: 18
                rightPadding: 18
                enabled: root.controller.hasPhoto && !root.controller.exporting && !root.controller.ai.blocksOutput && root.outputPath.trim().length > 0
                focusPolicy: Qt.ClickFocus
                text: root.controller.exporting ? root.controller.trKey("正在导出…") : root.controller.trKey("导出")
                onClicked: {
                    if (longEdgeSpin.activeFocus) {
                        root.forceActiveFocus()
                    }
                    if (root.limitLongEdge && longEdgeSpin.contentItem && longEdgeSpin.contentItem.text !== undefined) {
                        const parsed = Number(longEdgeSpin.valueFromText(longEdgeSpin.contentItem.text, longEdgeSpin.locale))
                        if (isFinite(parsed)) {
                            const clamped = Math.max(longEdgeSpin.from, Math.min(longEdgeSpin.to, Math.round(parsed)))
                            root.longEdgePx = clamped
                        }
                    }
                    root.controller.startExport(
                        root.outputPath,
                        root.exportFormat,
                        root.colorSpace,
                        root.jpegQuality,
                        root.tiffCompression,
                        root.limitLongEdge ? root.longEdgePx : 0,
                        root.outputSharpening,
                        root.includeLocation,
                        root.includeSerials
                    )
                }
                contentItem: Text {
                    text: parent.text
                    color: parent.enabled ? "#252110" : "#888890"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 4
                    color: parent.enabled ? (parent.hovered ? "#f7da6b" : "#f2ce48") : "#3a3a3f"
                }
            }
        }
    }
}
