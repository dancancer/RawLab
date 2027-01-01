import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "batchExportDialog"

    required property var controller
    readonly property var wf: root.controller ? root.controller.workflow : null

    property string outputDir: ""
    property string filenamePrefix: ""
    property int conflictPolicy: 1       // 0 = Overwrite, 1 = UniqueSuffix, 2 = SkipExisting
    property int exportFormat: 0         // 0 = JPEG, 1 = 16-bit TIFF
    property int colorSpace: 0           // 0 = sRGB, 1 = Display P3, 2 = Adobe RGB, 3 = ProPhoto RGB
    property int jpegQuality: 92
    property int tiffCompression: 0      // 0 = Deflate, 1 = LZW
    property bool limitLongEdge: false
    property int longEdgePx: 2048
    property int outputSharpening: 0
    property bool includeLocation: false
    property bool includeSerials: false
    readonly property int targetCount: root.wf ? root.wf.batchTargetCount : 0
    readonly property bool hasAiFailure: root.wf ? root.wf.batchExportItems.some(item => item.aiFailed === true) : false
    signal manageAiModelRequested()

    FontMetrics {
        id: labelMetrics
        font.pixelSize: Theme.captionSize
    }

    readonly property real labelWidth: {
        const keys = ["输出目录", "文件前缀", "格式", "照片质量", "TIFF 压缩", "尺寸"]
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
        return Math.max(minWord, Math.min(w, 124))
    }

    width: Math.max(580, Math.ceil(labelWidth) + 510)
    modal: true
    focus: true
    padding: 18
    closePolicy: (root.wf && root.wf.batchExportRunning) ? Popup.NoAutoClose : (Popup.CloseOnEscape | Popup.CloseOnPressOutside)

    function prepareForOpen() {
        if (root.wf && outputDir.trim().length === 0) {
            outputDir = root.wf.defaultBatchOutputDir()
        }
    }

    onOpened: prepareForOpen()

    FolderDialog {
        id: outputDirDialog
        title: root.controller.trKey("选择输出目录")
        onAccepted: {
            const p = selectedFolder.toString().replace(/^file:\/\//, "")
            if (p.length > 0) root.outputDir = decodeURIComponent(p)
        }
    }

    function statusLabel(st) {
        if (st === "running") return root.controller.trKey("导出中")
        if (st === "succeeded") return root.controller.trKey("已完成")
        if (st === "skipped") return root.controller.trKey("已跳过")
        if (st === "failed") return root.controller.trKey("失败")
        if (st === "cancelled") return root.controller.trKey("已取消")
        return root.controller.trKey("等待中")
    }

    function statusColor(st) {
        if (st === "running") return Theme.accent
        if (st === "succeeded") return Theme.success
        if (st === "skipped") return Theme.muted
        if (st === "failed") return Theme.danger
        return Theme.subtle
    }

    function formatBytes(b) {
        if (!b || b <= 0) return ""
        if (b >= 1024 * 1024) return (b / (1024.0 * 1024.0)).toFixed(2) + " MB"
        return Math.max(1, Math.round(b / 1024.0)) + " KB"
    }

    background: Rectangle {
        color: Theme.popupSurface
        border.width: 1
        border.color: Theme.outline
        radius: Theme.radiusPopup
    }

    contentItem: ColumnLayout {
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("批量导出")
                color: Theme.foreground
                font.pixelSize: Theme.titleSize
                font.weight: Font.DemiBold
            }
            Text {
                text: root.controller.trKey("待导出") + ": " + root.targetCount
                color: Theme.accent
                font.family: "monospace"
                font.pixelSize: Theme.captionSize
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.divider }

        // Output directory
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text { Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap; text: root.controller.trKey("输出目录"); color: Theme.muted; font.pixelSize: Theme.captionSize }
            TextField {
                objectName: "batchOutputDirField"
                Layout.fillWidth: true
                Layout.preferredHeight: Theme.controlHeight
                enabled: !root.wf || !root.wf.batchExportRunning
                text: root.outputDir
                color: Theme.foreground
                font.family: "monospace"
                font.pixelSize: Theme.captionSize
                onTextEdited: root.outputDir = text
                background: Rectangle { radius: Theme.radiusControl; color: Theme.inputSurface; border.width: parent.activeFocus ? 1 : 0; border.color: Theme.accent }
            }
            FlatButton {
                compact: true; implicitHeight: Theme.controlHeight; focusPolicy: Qt.ClickFocus
                enabled: !root.wf || !root.wf.batchExportRunning
                text: root.controller.trKey("浏览") + "…"
                onClicked: outputDirDialog.open()
            }
        }

        // Prefix + Conflict Policy
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text { Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap; text: root.controller.trKey("文件前缀"); color: Theme.muted; font.pixelSize: Theme.captionSize }
            TextField {
                Layout.preferredWidth: 110
                Layout.preferredHeight: Theme.compactHeight
                enabled: !root.wf || !root.wf.batchExportRunning
                text: root.filenamePrefix
                placeholderText: root.controller.trKey("可选")
                placeholderTextColor: Theme.subtle
                color: Theme.foreground
                font.family: "monospace"
                font.pixelSize: Theme.captionSize
                onTextEdited: root.filenamePrefix = text
                background: Rectangle { radius: Theme.radiusControl; color: Theme.inputSurface; border.width: parent.activeFocus ? 1 : 0; border.color: Theme.accent }
            }
            Text { text: root.controller.trKey("重名策略"); color: Theme.muted; font.pixelSize: Theme.captionSize }
            DarkComboBox {
                id: conflictCombo
                compact: true
                Layout.fillWidth: true
                focusPolicy: Qt.ClickFocus
                enabled: !root.wf || !root.wf.batchExportRunning
                model: [
                    root.controller.trKey("覆盖"),
                    root.controller.trKey("自动重命名"),
                    root.controller.trKey("跳过已存在")
                ]
                currentIndex: root.conflictPolicy
                onActivated: function(i) { root.conflictPolicy = i }
            }
        }

        // Format + Color space
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text { Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap; text: root.controller.trKey("格式"); color: Theme.muted; font.pixelSize: Theme.captionSize }
            FlatButton {
                Layout.preferredWidth: 88; compact: true; focusPolicy: Qt.ClickFocus
                enabled: !root.wf || !root.wf.batchExportRunning
                selected: root.exportFormat === 0
                text: "JPEG"
                onClicked: root.exportFormat = 0
            }
            FlatButton {
                Layout.preferredWidth: Math.max(100, implicitWidth); compact: true; focusPolicy: Qt.ClickFocus
                enabled: !root.wf || !root.wf.batchExportRunning
                selected: root.exportFormat === 1
                text: root.controller.trKey("16-bit TIFF")
                onClicked: root.exportFormat = 1
            }
            DarkComboBox {
                id: batchCsCombo
                compact: true
                Layout.fillWidth: true
                focusPolicy: Qt.ClickFocus
                enabled: !root.wf || !root.wf.batchExportRunning
                model: ["sRGB", "Display P3", "Adobe RGB (1998)", "ProPhoto RGB"]
                currentIndex: root.colorSpace
                onActivated: function(i) { root.colorSpace = i }
            }
        }

        // Quality / Long edge
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text { Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap; text: root.exportFormat === 0 ? root.controller.trKey("照片质量") : root.controller.trKey("TIFF 压缩"); color: Theme.muted; font.pixelSize: Theme.captionSize }
            Slider {
                id: batchQualitySlider
                visible: root.exportFormat === 0
                Layout.fillWidth: true
                Layout.minimumWidth: 84
                implicitHeight: 20
                enabled: !root.wf || !root.wf.batchExportRunning
                from: 1; to: 100; stepSize: 1; value: root.jpegQuality
                focusPolicy: Qt.ClickFocus
                onMoved: root.jpegQuality = Math.round(value)
                background: Rectangle {
                    x: batchQualitySlider.leftPadding
                    y: batchQualitySlider.topPadding + (batchQualitySlider.availableHeight - height) / 2
                    width: batchQualitySlider.availableWidth
                    height: Theme.sliderTrackHeight
                    radius: Theme.sliderTrackHeight / 2.0
                    color: Theme.outline
                }
                handle: Rectangle {
                    x: batchQualitySlider.leftPadding + batchQualitySlider.visualPosition * (batchQualitySlider.availableWidth - width)
                    y: batchQualitySlider.topPadding + (batchQualitySlider.availableHeight - height) / 2
                    implicitWidth: Theme.sliderThumbSize
                    implicitHeight: Theme.sliderThumbSize
                    radius: Theme.sliderThumbSize / 2.0
                    color: batchQualitySlider.pressed ? "#ffffff" : Theme.foreground
                    border.width: 1
                    border.color: Theme.canvasSurface
                }
            }
            Text {
                visible: root.exportFormat === 0
                Layout.preferredWidth: 28
                text: root.jpegQuality.toString()
                color: Theme.foreground; font.family: "monospace"; font.pixelSize: Theme.captionSize
            }
            RowLayout {
                visible: root.exportFormat === 1
                spacing: 4
                FlatButton {
                    compact: true; implicitHeight: 24; focusPolicy: Qt.ClickFocus
                    enabled: !root.wf || !root.wf.batchExportRunning
                    selected: root.tiffCompression === 0
                    text: "Deflate"
                    onClicked: root.tiffCompression = 0
                }
                FlatButton {
                    compact: true; implicitHeight: 24; focusPolicy: Qt.ClickFocus
                    enabled: !root.wf || !root.wf.batchExportRunning
                    selected: root.tiffCompression === 1
                    text: "LZW"
                    onClicked: root.tiffCompression = 1
                }
                Item { Layout.fillWidth: true }
            }
        }

        // Dimensions (Limit Long Edge) — 独立一行避免在德/法/西语下与压缩按钮挤出右边界
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text { Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap; text: root.controller.trKey("尺寸"); color: Theme.muted; font.pixelSize: Theme.captionSize }
            CheckBox {
                checked: root.limitLongEdge
                enabled: !root.wf || !root.wf.batchExportRunning
                onToggled: root.limitLongEdge = checked
                text: root.controller.trKey("限制长边")
                contentItem: Text { leftPadding: 20; text: parent.text; color: Theme.foreground; font.pixelSize: Theme.captionSize; verticalAlignment: Text.AlignVCenter }
                indicator: Rectangle {
                    implicitWidth: 14; implicitHeight: 14; y: (parent.height - height) / 2; radius: Theme.radiusPreview
                    color: parent.checked ? Theme.accent : Theme.inputSurface; border.width: 1; border.color: parent.checked ? Theme.accent : Theme.subtle
                    Text { anchors.centerIn: parent; visible: parent.parent.checked; text: "✓"; color: Theme.accentText; font.pixelSize: 9; font.bold: true }
                }
            }
            SpinBox {
                id: batchLongEdgeSpin
                objectName: "batchLongEdgeSpin"
                visible: root.limitLongEdge
                Layout.preferredWidth: 118
                Layout.preferredHeight: Theme.compactHeight
                enabled: !root.wf || !root.wf.batchExportRunning
                from: 512; to: 65500; stepSize: 256; value: root.longEdgePx; editable: true
                onValueModified: root.longEdgePx = value
                contentItem: TextInput {
                    z: 2
                    text: batchLongEdgeSpin.textFromValue(batchLongEdgeSpin.value, batchLongEdgeSpin.locale)
                    font.family: "monospace"; font.pixelSize: Theme.captionSize; color: Theme.foreground
                    selectionColor: Theme.accent; selectedTextColor: Theme.accentText
                    horizontalAlignment: Qt.AlignHCenter; verticalAlignment: Qt.AlignVCenter
                    readOnly: !batchLongEdgeSpin.editable; validator: batchLongEdgeSpin.validator
                    inputMethodHints: Qt.ImhFormattedNumbersOnly
                }
                up.indicator: Rectangle {
                    x: batchLongEdgeSpin.width - width; height: parent.height; implicitWidth: 24; radius: Theme.radiusSmall
                    color: batchLongEdgeSpin.up.pressed ? Theme.pressedSurface : (batchLongEdgeSpin.up.hovered ? Theme.hoverSurface : Theme.raisedSurface)
                    Text { anchors.centerIn: parent; text: "+"; color: Theme.foreground; font.pixelSize: Theme.bodySize }
                }
                down.indicator: Rectangle {
                    x: 0; height: parent.height; implicitWidth: 24; radius: Theme.radiusSmall
                    color: batchLongEdgeSpin.down.pressed ? Theme.pressedSurface : (batchLongEdgeSpin.down.hovered ? Theme.hoverSurface : Theme.raisedSurface)
                    Text { anchors.centerIn: parent; text: "−"; color: Theme.foreground; font.pixelSize: Theme.bodySize }
                }
                background: Rectangle { radius: Theme.radiusSmall; color: Theme.inputSurface; border.width: batchLongEdgeSpin.activeFocus ? 1 : 0; border.color: Theme.accent }
            }
            Text {
                visible: root.limitLongEdge
                text: "px"
                color: Theme.muted
                font.pixelSize: Theme.captionSize
                verticalAlignment: Text.AlignVCenter
            }
            Item { Layout.fillWidth: true }
        }

        // Progress bar & Queue list
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 6
            visible: root.wf && root.wf.batchExportItems.length > 0

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 6
                radius: 3
                color: Theme.progressSurface
                Rectangle {
                    width: parent.width * (root.wf ? Math.max(0.0, Math.min(1.0, root.wf.batchExportProgress)) : 0.0)
                    height: parent.height
                    radius: 3
                    color: Theme.accent
                }
            }

            Text {
                objectName: "batchExportStatusLabel"
                Layout.fillWidth: true
                text: root.wf ? root.wf.batchExportStatusMessage : ""
                color: (root.wf && root.wf.batchExportRunning) ? Theme.accent : Theme.foreground
                font.pixelSize: Theme.captionSize
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 164
                radius: Theme.radiusSmall
                color: Theme.inputSurface

                ListView {
                    objectName: "batchExportQueueList"
                    anchors.fill: parent
                    anchors.margins: 6
                    clip: true
                    spacing: 4
                    model: root.wf ? root.wf.batchExportItems : []

                    delegate: Rectangle {
                        required property var modelData
                        width: ListView.view.width
                        height: messageText.visible ? messageText.implicitHeight + 34 : 28
                        radius: Theme.radiusPreview
                        color: Theme.raisedSurface

                        Text {
                            id: messageText
                            objectName: "batchItemMessage"
                            visible: text.length > 0
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.margins: 8
                            text: modelData.message || ""
                            color: modelData.status === "failed" ? Theme.danger : Theme.muted
                            font.pixelSize: Theme.smallSize
                            wrapMode: Text.Wrap
                        }

                        RowLayout {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            height: 28
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            spacing: 8

                            Text {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 0
                                text: modelData.fileName || ""
                                color: Theme.foreground
                                font.family: "monospace"
                                font.pixelSize: Theme.captionSize
                                elide: Text.ElideMiddle
                            }

                            Text {
                                visible: (modelData.bytesWritten || 0) > 0
                                text: root.formatBytes(modelData.bytesWritten)
                                color: Theme.subtle
                                font.family: "monospace"
                                font.pixelSize: Theme.smallSize
                            }

                            Text {
                                text: root.statusLabel(modelData.status)
                                color: root.statusColor(modelData.status)
                                font.pixelSize: Theme.smallSize
                                font.weight: Font.DemiBold
                            }
                        }
                    }
                }
            }
        }

        AiActionButton {
            objectName: "batchAiManageButton"
            visible: root.hasAiFailure && root.controller.ai.phase !== AiDenoiseController.UnavailableBuild
            enabled: !root.wf.batchExportRunning
            text: root.controller.trKey("AI 降噪模型管理")
            onClicked: root.manageAiModelRequested()
        }

        // Footer actions
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Item { Layout.fillWidth: true }

            FlatButton {
                objectName: "batchExportCancelButton"
                visible: root.wf && root.wf.batchExportRunning
                destructive: true
                implicitHeight: 30; leftPadding: 14; rightPadding: 14; focusPolicy: Qt.ClickFocus
                text: root.controller.trKey("停止导出")
                onClicked: if (root.wf) root.wf.cancelBatchExport()
            }

            FlatButton {
                implicitHeight: 30; leftPadding: 14; rightPadding: 14; focusPolicy: Qt.ClickFocus
                enabled: !root.wf || !root.wf.batchExportRunning
                text: root.controller.trKey("关闭")
                onClicked: root.close()
            }

            FlatButton {
                objectName: "batchExportStartButton"
                primary: true
                implicitHeight: 30; leftPadding: 16; rightPadding: 16; focusPolicy: Qt.ClickFocus
                enabled: (!root.wf || !root.wf.batchExportRunning) && root.targetCount > 0 && root.outputDir.trim().length > 0
                text: root.controller.trKey("开始批量导出")
                onClicked: {
                    if (batchLongEdgeSpin.activeFocus) {
                        root.forceActiveFocus()
                    }
                    if (root.limitLongEdge && batchLongEdgeSpin.contentItem && batchLongEdgeSpin.contentItem.text !== undefined) {
                        const txt = String(batchLongEdgeSpin.contentItem.text).trim()
                        if (txt.length > 0) {
                            try {
                                const parsed = Number(batchLongEdgeSpin.valueFromText(txt, batchLongEdgeSpin.locale))
                                if (isFinite(parsed)) {
                                    root.longEdgePx = Math.max(batchLongEdgeSpin.from, Math.min(batchLongEdgeSpin.to, Math.round(parsed)))
                                }
                            } catch (e) {}
                        }
                    }
                    if (root.wf) {
                        root.wf.startBatchExport(
                            root.outputDir,
                            root.filenamePrefix,
                            root.conflictPolicy,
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
}
