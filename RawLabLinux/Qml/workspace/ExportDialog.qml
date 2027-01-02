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
        font.pixelSize: Theme.bodySize
    }

    // 按当前语言计算左列宽：多词长译文允许换行以免挤压右侧控件，但至少容纳最长单个词防止词内溢出。
    readonly property real labelWidth: {
        const keys = ["格式", "色彩空间", "照片质量", "预计大小", "TIFF 压缩", "尺寸", "输出锐化", "位置与隐私", "输出路径"]
        let w = 84
        let minWord = 84
        for (let i = 0; i < keys.length; ++i) {
            const s = root.controller.trKey(keys[i])
            w = Math.max(w, Math.ceil(labelMetrics.advanceWidth(s)) + 8)
            const words = s.split(/\s+/)
            for (let j = 0; j < words.length; ++j) {
                minWord = Math.max(minWord, Math.ceil(labelMetrics.advanceWidth(words[j])) + 8)
            }
        }
        return Math.max(minWord, Math.min(w, 128))
    }

    width: Math.max(500, Math.ceil(labelWidth) + 420)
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
        color: Theme.popupSurface
        border.width: 1
        border.color: Theme.outline
        radius: Theme.radiusPopup
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("导出照片")
                color: Theme.foreground
                font.pixelSize: Theme.titleSize
                font.weight: Font.DemiBold
            }
            Text {
                text: root.controller.fileName
                color: Theme.muted
                font.family: "monospace"
                font.pixelSize: Theme.captionSize
                elide: Text.ElideMiddle
                Layout.maximumWidth: 220
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.divider
        }

        // Format selector: JPEG vs 16-bit TIFF
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                text: root.controller.trKey("格式")
                color: Theme.muted
                font.pixelSize: Theme.bodySize
            }
            FlatButton {
                objectName: "exportFormatJpegBtn"
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                focusPolicy: Qt.ClickFocus
                selected: root.exportFormat === 0
                text: "JPEG"
                onClicked: {
                    root.exportFormat = 0
                    root.updateExtensionForFormat()
                    root.refreshEstimate()
                }
            }
            FlatButton {
                objectName: "exportFormatTiffBtn"
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                focusPolicy: Qt.ClickFocus
                selected: root.exportFormat === 1
                text: root.controller.trKey("16-bit TIFF")
                onClicked: {
                    root.exportFormat = 1
                    root.updateExtensionForFormat()
                    root.refreshEstimate()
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
                color: Theme.muted
                font.pixelSize: Theme.bodySize
            }
            DarkComboBox {
                id: colorSpaceCombo
                objectName: "exportColorSpaceCombo"
                Layout.fillWidth: true
                focusPolicy: Qt.ClickFocus
                model: ["sRGB", "Display P3", "Adobe RGB (1998)", "ProPhoto RGB"]
                currentIndex: root.colorSpace
                onActivated: function(index) {
                    root.colorSpace = index
                    root.refreshEstimate()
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
                    color: Theme.muted
                    font.pixelSize: Theme.bodySize
                }
                Slider {
                    id: qualitySlider
                    Layout.fillWidth: true
                    implicitHeight: 20
                    from: 1; to: 100; stepSize: 1; value: root.jpegQuality
                    focusPolicy: Qt.ClickFocus
                    onMoved: {
                        root.jpegQuality = Math.round(value)
                        root.refreshEstimate()
                    }
                    background: Rectangle {
                        x: qualitySlider.leftPadding
                        y: qualitySlider.topPadding + (qualitySlider.availableHeight - height) / 2
                        width: qualitySlider.availableWidth
                        height: Theme.sliderTrackHeight
                        radius: Theme.sliderTrackHeight / 2.0
                        color: Theme.outline
                    }
                    handle: Rectangle {
                        x: qualitySlider.leftPadding + qualitySlider.visualPosition * (qualitySlider.availableWidth - width)
                        y: qualitySlider.topPadding + (qualitySlider.availableHeight - height) / 2
                        implicitWidth: Theme.sliderThumbSize
                        implicitHeight: Theme.sliderThumbSize
                        radius: Theme.sliderThumbSize / 2.0
                        color: qualitySlider.pressed ? "#ffffff" : Theme.foreground
                        border.width: 1
                        border.color: Theme.canvasSurface
                    }
                }
                Text {
                    Layout.preferredWidth: 36
                    text: root.jpegQuality.toString()
                    color: Theme.foreground
                    font.family: "monospace"
                    font.pixelSize: Theme.captionSize
                    horizontalAlignment: Text.AlignRight
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text {
                    Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                    text: root.controller.trKey("预计大小")
                    color: Theme.muted
                    font.pixelSize: Theme.captionSize
                }
                Text {
                    objectName: "exportEstimatedSizeLabel"
                    Layout.fillWidth: true
                    text: root.estimatedSizeText
                    color: Theme.accent
                    font.family: "monospace"
                    font.pixelSize: Theme.captionSize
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
                color: Theme.muted
                font.pixelSize: Theme.bodySize
            }
            FlatButton {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                compact: true
                focusPolicy: Qt.ClickFocus
                selected: root.tiffCompression === 0
                text: "Deflate"
                onClicked: root.tiffCompression = 0
            }
            FlatButton {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                compact: true
                focusPolicy: Qt.ClickFocus
                selected: root.tiffCompression === 1
                text: "LZW"
                onClicked: root.tiffCompression = 1
            }
        }

        // Dimensions (Native vs Limit Long Edge)
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: 4
                text: root.controller.trKey("尺寸")
                color: Theme.muted
                font.pixelSize: Theme.bodySize
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 6

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    FlatButton {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        compact: true
                        focusPolicy: Qt.ClickFocus
                        selected: !root.limitLongEdge
                        text: root.controller.trKey("原始尺寸")
                        onClicked: {
                            root.limitLongEdge = false
                            root.refreshEstimate()
                        }
                    }
                    FlatButton {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        compact: true
                        focusPolicy: Qt.ClickFocus
                        selected: root.limitLongEdge
                        text: root.controller.trKey("限制长边")
                        onClicked: {
                            root.limitLongEdge = true
                            root.refreshEstimate()
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: root.limitLongEdge
                    spacing: 6

                    SpinBox {
                        id: longEdgeSpin
                        objectName: "exportLongEdgeSpin"
                        Layout.preferredWidth: 118
                        Layout.preferredHeight: Theme.compactHeight
                        from: 512; to: 65500; stepSize: 256; value: root.longEdgePx; editable: true
                        onValueModified: { root.longEdgePx = value; root.refreshEstimate() }
                        contentItem: TextInput {
                            z: 2; text: longEdgeSpin.textFromValue(longEdgeSpin.value, longEdgeSpin.locale)
                            font.family: "monospace"; font.pixelSize: Theme.captionSize; color: Theme.foreground
                            selectionColor: Theme.accent; selectedTextColor: Theme.accentText
                            horizontalAlignment: Qt.AlignHCenter; verticalAlignment: Qt.AlignVCenter
                            readOnly: !longEdgeSpin.editable; validator: longEdgeSpin.validator; inputMethodHints: Qt.ImhFormattedNumbersOnly
                        }
                        up.indicator: Rectangle {
                            x: longEdgeSpin.width - width; height: parent.height; implicitWidth: 24; radius: Theme.radiusSmall
                            color: longEdgeSpin.up.pressed ? Theme.pressedSurface : (longEdgeSpin.up.hovered ? Theme.hoverSurface : Theme.raisedSurface)
                            Text { anchors.centerIn: parent; text: "+"; color: Theme.foreground; font.pixelSize: Theme.bodySize }
                        }
                        down.indicator: Rectangle {
                            x: 0; height: parent.height; implicitWidth: 24; radius: Theme.radiusSmall
                            color: longEdgeSpin.down.pressed ? Theme.pressedSurface : (longEdgeSpin.down.hovered ? Theme.hoverSurface : Theme.raisedSurface)
                            Text { anchors.centerIn: parent; text: "−"; color: Theme.foreground; font.pixelSize: Theme.bodySize }
                        }
                        background: Rectangle { radius: Theme.radiusSmall; color: Theme.inputSurface; border.width: longEdgeSpin.activeFocus ? 1 : 0; border.color: Theme.accent }
                    }

                    Text {
                        text: "px"
                        color: Theme.muted
                        font.pixelSize: Theme.captionSize
                        verticalAlignment: Text.AlignVCenter
                    }

                    Item { Layout.fillWidth: true }
                }
            }
        }

        // Output Sharpening
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                text: root.controller.trKey("输出锐化")
                color: Theme.muted
                font.pixelSize: Theme.bodySize
            }
            DarkComboBox {
                id: sharpenCombo
                Layout.fillWidth: true
                focusPolicy: Qt.ClickFocus
                model: [
                    root.controller.trKey("关"),
                    root.controller.trKey("低"),
                    root.controller.trKey("标准"),
                    root.controller.trKey("高")
                ]
                currentIndex: root.outputSharpening
                onActivated: function(index) { root.outputSharpening = index }
            }
        }

        // Metadata Privacy
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap
                text: root.controller.trKey("位置与隐私")
                color: Theme.muted
                font.pixelSize: Theme.bodySize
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
                        color: Theme.foreground
                        font.pixelSize: Theme.captionSize
                        verticalAlignment: Text.AlignVCenter
                    }
                    indicator: Rectangle {
                        implicitWidth: 16; implicitHeight: 16
                        y: (parent.height - height) / 2
                        radius: Theme.radiusPreview
                        color: parent.checked ? Theme.accent : Theme.inputSurface
                        border.width: 1
                        border.color: parent.checked ? Theme.accent : Theme.subtle
                        Text {
                            anchors.centerIn: parent
                            visible: parent.parent.checked
                            text: "✓"
                            color: Theme.accentText
                            font.pixelSize: Theme.captionSize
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
                        color: Theme.foreground
                        font.pixelSize: Theme.captionSize
                        verticalAlignment: Text.AlignVCenter
                    }
                    indicator: Rectangle {
                        implicitWidth: 16; implicitHeight: 16
                        y: (parent.height - height) / 2
                        radius: Theme.radiusPreview
                        color: parent.checked ? Theme.accent : Theme.inputSurface
                        border.width: 1
                        border.color: parent.checked ? Theme.accent : Theme.subtle
                        Text {
                            anchors.centerIn: parent
                            visible: parent.parent.checked
                            text: "✓"
                            color: Theme.accentText
                            font.pixelSize: Theme.captionSize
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
                color: Theme.muted
                font.pixelSize: Theme.bodySize
            }
            TextField {
                Layout.fillWidth: true
                Layout.preferredHeight: Theme.controlHeight
                text: root.outputPath
                color: Theme.foreground
                font.family: "monospace"
                font.pixelSize: Theme.captionSize
                onTextEdited: root.outputPath = text
                background: Rectangle {
                    radius: Theme.radiusControl
                    color: Theme.inputSurface
                    border.width: parent.activeFocus ? 1 : 0
                    border.color: Theme.accent
                }
            }
            FlatButton {
                compact: true
                implicitHeight: Theme.controlHeight
                focusPolicy: Qt.ClickFocus
                text: root.controller.trKey("浏览") + "…"
                onClicked: saveFileDialog.open()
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
                color: Theme.danger
                font.pixelSize: Theme.captionSize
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
            color: root.controller.exporting ? Theme.accent : Theme.muted
            font.pixelSize: Theme.captionSize
            wrapMode: Text.Wrap
        }

        // Footer action buttons
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Item { Layout.fillWidth: true }
            FlatButton {
                implicitHeight: 30
                leftPadding: 14
                rightPadding: 14
                focusPolicy: Qt.ClickFocus
                text: root.controller.trKey("取消")
                onClicked: root.close()
            }
            FlatButton {
                objectName: "exportConfirmButton"
                primary: true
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
            }
        }
    }
}
