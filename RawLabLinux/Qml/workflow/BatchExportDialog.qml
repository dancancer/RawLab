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
        font.pixelSize: 11
    }

    // 与单张导出窗口一致：按当前语言最长左侧标签计算列宽，避免长译文压到右侧控件。
    readonly property real labelWidth: {
        const keys = ["输出目录", "文件前缀", "格式", "照片质量", "TIFF 压缩"]
        let w = 86
        for (let i = 0; i < keys.length; ++i) {
            w = Math.max(w, Math.ceil(labelMetrics.advanceWidth(root.controller.trKey(keys[i]))) + 8)
        }
        return w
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

    component DarkComboBox: ComboBox {
        id: combo
        focusPolicy: Qt.ClickFocus
        contentItem: Text {
            leftPadding: 8; rightPadding: 20
            text: combo.displayText
            color: "#eeeef2"
            font.pixelSize: 11
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 4; color: "#212124"; border.width: 1
            border.color: combo.popup.visible ? "#f2ce48" : "#444449"
        }
        delegate: ItemDelegate {
            width: Math.max(0, combo.width - 8)
            height: 26
            highlighted: combo.highlightedIndex === index
            contentItem: Text {
                text: modelData
                color: highlighted ? "#f2ce48" : "#eeeef2"
                font.pixelSize: 11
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
                implicitHeight: contentHeight
                model: combo.popup.visible ? combo.delegateModel : null
                currentIndex: combo.highlightedIndex
            }
            background: Rectangle {
                radius: 5; color: "#292c32"; border.width: 1; border.color: "#444449"
            }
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
        if (st === "running") return "#f2ce48"
        if (st === "succeeded") return "#7ee08f"
        if (st === "skipped") return "#b1b1bc"
        if (st === "failed") return "#ff8c8c"
        return "#848490"
    }

    function formatBytes(b) {
        if (!b || b <= 0) return ""
        if (b >= 1024 * 1024) return (b / (1024.0 * 1024.0)).toFixed(2) + " MB"
        return Math.max(1, Math.round(b / 1024.0)) + " KB"
    }

    background: Rectangle {
        color: "#292c32"
        border.width: 1
        border.color: "#444449"
        radius: 6
    }

    contentItem: ColumnLayout {
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("批量导出")
                color: "#eeeef2"
                font.pixelSize: 15
                font.weight: Font.DemiBold
            }
            Text {
                text: root.controller.trKey("待导出") + ": " + root.targetCount
                color: "#f2ce48"
                font.family: "monospace"
                font.pixelSize: 11
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#444449" }

        // Output directory
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text { Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap; text: root.controller.trKey("输出目录"); color: "#b1b1bc"; font.pixelSize: 11 }
            TextField {
                objectName: "batchOutputDirField"
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                enabled: !root.wf || !root.wf.batchExportRunning
                text: root.outputDir
                color: "#eeeef2"
                font.family: "monospace"
                font.pixelSize: 11
                onTextEdited: root.outputDir = text
                background: Rectangle { radius: 4; color: "#212124"; border.width: 1; border.color: parent.activeFocus ? "#f2ce48" : "#444449" }
            }
            Button {
                implicitHeight: 28; leftPadding: 10; rightPadding: 10; focusPolicy: Qt.ClickFocus
                enabled: !root.wf || !root.wf.batchExportRunning
                text: root.controller.trKey("浏览") + "…"
                onClicked: outputDirDialog.open()
                contentItem: Text { text: parent.text; color: "#eeeef2"; font.pixelSize: 11; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 4; color: parent.hovered ? "#3a3c43" : "#212124"; border.width: 1; border.color: "#444449" }
            }
        }

        // Prefix + Conflict Policy
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text { Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap; text: root.controller.trKey("文件前缀"); color: "#b1b1bc"; font.pixelSize: 11 }
            TextField {
                Layout.preferredWidth: 110
                Layout.preferredHeight: 26
                enabled: !root.wf || !root.wf.batchExportRunning
                text: root.filenamePrefix
                placeholderText: root.controller.trKey("可选")
                placeholderTextColor: "#787882"
                color: "#eeeef2"
                font.family: "monospace"
                font.pixelSize: 11
                onTextEdited: root.filenamePrefix = text
                background: Rectangle { radius: 4; color: "#212124"; border.width: 1; border.color: parent.activeFocus ? "#f2ce48" : "#444449" }
            }
            Text { text: root.controller.trKey("重名策略"); color: "#b1b1bc"; font.pixelSize: 11 }
            DarkComboBox {
                id: conflictCombo
                Layout.fillWidth: true
                Layout.preferredHeight: 26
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
            Text { Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap; text: root.controller.trKey("格式"); color: "#b1b1bc"; font.pixelSize: 11 }
            Button {
                Layout.preferredWidth: 88; implicitHeight: 26; focusPolicy: Qt.ClickFocus
                enabled: !root.wf || !root.wf.batchExportRunning
                readonly property bool selected: root.exportFormat === 0
                onClicked: root.exportFormat = 0
                contentItem: Text { text: "JPEG"; color: parent.selected ? "#252110" : "#eeeef2"; font.pixelSize: 11; font.weight: parent.selected ? Font.DemiBold : Font.Normal; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 4; color: parent.selected ? "#f2ce48" : "#212124"; border.width: 1; border.color: parent.selected ? "#f2ce48" : "#444449" }
            }
            Button {
                Layout.preferredWidth: Math.max(100, implicitWidth); implicitHeight: 26; leftPadding: 10; rightPadding: 10; focusPolicy: Qt.ClickFocus
                enabled: !root.wf || !root.wf.batchExportRunning
                readonly property bool selected: root.exportFormat === 1
                onClicked: root.exportFormat = 1
                contentItem: Text { text: root.controller.trKey("16-bit TIFF"); color: parent.selected ? "#252110" : "#eeeef2"; font.pixelSize: 11; font.weight: parent.selected ? Font.DemiBold : Font.Normal; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 4; color: parent.selected ? "#f2ce48" : "#212124"; border.width: 1; border.color: parent.selected ? "#f2ce48" : "#444449" }
            }
            DarkComboBox {
                id: batchCsCombo
                Layout.fillWidth: true
                Layout.preferredHeight: 26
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
            Text { Layout.preferredWidth: root.labelWidth; Layout.minimumWidth: root.labelWidth; wrapMode: Text.WordWrap; text: root.exportFormat === 0 ? root.controller.trKey("照片质量") : root.controller.trKey("TIFF 压缩"); color: "#b1b1bc"; font.pixelSize: 11 }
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
                    height: 3
                    radius: 1.5
                    color: "#3b3e47"
                    Rectangle {
                        width: batchQualitySlider.visualPosition * parent.width
                        height: parent.height
                        radius: 1.5
                        color: "#f2ce48"
                    }
                }
                handle: Rectangle {
                    x: batchQualitySlider.leftPadding + batchQualitySlider.visualPosition * (batchQualitySlider.availableWidth - width)
                    y: batchQualitySlider.topPadding + (batchQualitySlider.availableHeight - height) / 2
                    implicitWidth: 12
                    implicitHeight: 12
                    radius: 6
                    color: batchQualitySlider.pressed ? "#ffe37a" : "#f2ce48"
                    border.width: 1
                    border.color: "#1c1c1e"
                }
            }
            Text {
                visible: root.exportFormat === 0
                Layout.preferredWidth: 28
                text: root.jpegQuality.toString()
                color: "#eeeef2"; font.family: "monospace"; font.pixelSize: 11
            }
            RowLayout {
                visible: root.exportFormat === 1
                spacing: 4
                Button {
                    implicitHeight: 24; leftPadding: 8; rightPadding: 8; focusPolicy: Qt.ClickFocus
                    enabled: !root.wf || !root.wf.batchExportRunning
                    readonly property bool selected: root.tiffCompression === 0
                    onClicked: root.tiffCompression = 0
                    contentItem: Text { text: "Deflate"; color: parent.selected ? "#252110" : "#eeeef2"; font.pixelSize: 10 }
                    background: Rectangle { radius: 4; color: parent.selected ? "#f2ce48" : "#212124"; border.width: 1; border.color: "#444449" }
                }
                Button {
                    implicitHeight: 24; leftPadding: 8; rightPadding: 8; focusPolicy: Qt.ClickFocus
                    enabled: !root.wf || !root.wf.batchExportRunning
                    readonly property bool selected: root.tiffCompression === 1
                    onClicked: root.tiffCompression = 1
                    contentItem: Text { text: "LZW"; color: parent.selected ? "#252110" : "#eeeef2"; font.pixelSize: 10 }
                    background: Rectangle { radius: 4; color: parent.selected ? "#f2ce48" : "#212124"; border.width: 1; border.color: "#444449" }
                }
            }
            CheckBox {
                checked: root.limitLongEdge
                enabled: !root.wf || !root.wf.batchExportRunning
                onToggled: root.limitLongEdge = checked
                text: root.controller.trKey("限制长边")
                contentItem: Text { leftPadding: 20; text: parent.text; color: "#eeeef2"; font.pixelSize: 11; verticalAlignment: Text.AlignVCenter }
                indicator: Rectangle {
                    implicitWidth: 14; implicitHeight: 14; y: (parent.height - height) / 2; radius: 3
                    color: parent.checked ? "#f2ce48" : "#212124"; border.width: 1; border.color: parent.checked ? "#f2ce48" : "#787882"
                    Text { anchors.centerIn: parent; visible: parent.parent.checked; text: "✓"; color: "#252110"; font.pixelSize: 9; font.bold: true }
                }
            }
            SpinBox {
                id: batchLongEdgeSpin
                objectName: "batchLongEdgeSpin"
                visible: root.limitLongEdge
                Layout.preferredWidth: 114
                Layout.preferredHeight: 26
                enabled: !root.wf || !root.wf.batchExportRunning
                from: 512; to: 65500; stepSize: 256; value: root.longEdgePx; editable: true
                onValueModified: root.longEdgePx = value
                contentItem: TextInput {
                    z: 2
                    text: batchLongEdgeSpin.textFromValue(batchLongEdgeSpin.value, batchLongEdgeSpin.locale)
                    font.family: "monospace"
                    font.pixelSize: 11
                    color: "#eeeef2"
                    selectionColor: "#f2ce48"
                    selectedTextColor: "#252110"
                    horizontalAlignment: Qt.AlignHCenter
                    verticalAlignment: Qt.AlignVCenter
                    readOnly: !batchLongEdgeSpin.editable
                    validator: batchLongEdgeSpin.validator
                    inputMethodHints: Qt.ImhFormattedNumbersOnly
                }
                up.indicator: Rectangle {
                    x: batchLongEdgeSpin.width - width
                    height: parent.height
                    implicitWidth: 24
                    radius: 4
                    color: batchLongEdgeSpin.up.pressed ? "#444752" : (batchLongEdgeSpin.up.hovered ? "#343740" : "#25262b")
                    border.width: 1
                    border.color: "#444449"
                    Text { anchors.centerIn: parent; text: "+"; color: "#eeeef2"; font.pixelSize: 12 }
                }
                down.indicator: Rectangle {
                    x: 0
                    height: parent.height
                    implicitWidth: 24
                    radius: 4
                    color: batchLongEdgeSpin.down.pressed ? "#444752" : (batchLongEdgeSpin.down.hovered ? "#343740" : "#25262b")
                    border.width: 1
                    border.color: "#444449"
                    Text { anchors.centerIn: parent; text: "−"; color: "#eeeef2"; font.pixelSize: 12 }
                }
                background: Rectangle {
                    radius: 4
                    color: "#212124"
                    border.width: 1
                    border.color: batchLongEdgeSpin.activeFocus ? "#f2ce48" : "#444449"
                }
            }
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
                color: "#1b1d21"
                Rectangle {
                    width: parent.width * (root.wf ? Math.max(0.0, Math.min(1.0, root.wf.batchExportProgress)) : 0.0)
                    height: parent.height
                    radius: 3
                    color: "#f2ce48"
                }
            }

            Text {
                objectName: "batchExportStatusLabel"
                Layout.fillWidth: true
                text: root.wf ? root.wf.batchExportStatusMessage : ""
                color: (root.wf && root.wf.batchExportRunning) ? "#f2ce48" : "#d8d8e2"
                font.pixelSize: 11
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 164
                radius: 4
                color: "#1c1e22"
                border.width: 1
                border.color: "#363840"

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
                        radius: 3
                        color: "#25272d"

                        Text {
                            id: messageText
                            objectName: "batchItemMessage"
                            visible: text.length > 0
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.margins: 8
                            text: modelData.message || ""
                            color: modelData.status === "failed" ? "#ffb09b" : "#a5a5b0"
                            font.pixelSize: 10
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
                                color: "#eeeef2"
                                font.family: "monospace"
                                font.pixelSize: 11
                                elide: Text.ElideMiddle
                            }

                            Text {
                                visible: (modelData.bytesWritten || 0) > 0
                                text: root.formatBytes(modelData.bytesWritten)
                                color: "#848490"
                                font.family: "monospace"
                                font.pixelSize: 10
                            }

                            Text {
                                text: root.statusLabel(modelData.status)
                                color: root.statusColor(modelData.status)
                                font.pixelSize: 10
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

            Button {
                objectName: "batchExportCancelButton"
                visible: root.wf && root.wf.batchExportRunning
                implicitHeight: 30; leftPadding: 14; rightPadding: 14; focusPolicy: Qt.ClickFocus
                text: root.controller.trKey("停止导出")
                onClicked: if (root.wf) root.wf.cancelBatchExport()
                contentItem: Text { text: parent.text; color: "#ffb09b"; font.pixelSize: 12; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 4; color: parent.hovered ? "#42282a" : "#2b2122"; border.width: 1; border.color: "#7a4448" }
            }

            Button {
                implicitHeight: 30; leftPadding: 14; rightPadding: 14; focusPolicy: Qt.ClickFocus
                enabled: !root.wf || !root.wf.batchExportRunning
                text: root.controller.trKey("关闭")
                onClicked: root.close()
                contentItem: Text { text: parent.text; color: parent.enabled ? "#eeeef2" : "#6c6d78"; font.pixelSize: 12; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 4; color: parent.hovered ? "#3a3c43" : "#212124"; border.width: 1; border.color: "#444449" }
            }

            Button {
                objectName: "batchExportStartButton"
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
                contentItem: Text { text: parent.text; color: parent.enabled ? "#252110" : "#888890"; font.pixelSize: 12; font.weight: Font.DemiBold; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 4; color: parent.enabled ? (parent.hovered ? "#f7da6b" : "#f2ce48") : "#3a3a3f" }
            }
        }
    }
}
