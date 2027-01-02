import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "statusBarRow"

    required property var controller
    signal agentPillClicked()
    signal colorPillClicked()

    implicitHeight: 36
    color: Theme.raisedSurface

    function gpuModeToIndex(mode) {
        if (mode === 0) return 1
        if (mode === 2) return 2
        return 0
    }

    function indexToGpuMode(idx) {
        if (idx === 1) return 0
        if (idx === 2) return 2
        return 1
    }

    // 非“适合窗口”时在预览尺寸后拼接缩放比例；“适合窗口”时不显示（与 Mac 一致）。
    readonly property string previewMetricsText: {
        if (!root.controller.hasPhoto) return root.controller.trKey("就绪")
        const sizeText = (root.controller.imageWidth > 0 && root.controller.imageHeight > 0)
            ? (root.controller.trKey("预览") + " " + root.controller.imageWidth + " × " + root.controller.imageHeight)
            : ""
        const zoomText = !root.controller.fitMode
            ? (Math.round(root.controller.zoomScale * 100) + "%")
            : ""
        if (sizeText.length > 0 && zoomText.length > 0) return sizeText + " · " + zoomText
        if (sizeText.length > 0) return sizeText
        if (zoomText.length > 0) return zoomText
        return root.controller.fileName.length > 0 ? "" : root.controller.trKey("就绪")
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 1
        color: Theme.divider
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            spacing: 6

            Rectangle {
                visible: root.controller.renderIndicatorVisible
                Layout.preferredWidth: 6
                Layout.preferredHeight: 6
                radius: 3
                color: Theme.accent
            }

            Text {
                id: statusPreviewSummary
                objectName: "statusPreviewSummary"
                visible: text.length > 0
                text: root.controller.renderIndicatorVisible
                      ? root.controller.trKey("正在显影…")
                      : root.previewMetricsText
                color: root.controller.renderIndicatorVisible ? Theme.accent : Theme.muted
                font.pixelSize: Theme.captionSize
                verticalAlignment: Text.AlignVCenter
            }

            // 宽度不足时先省略文件名，保证尺寸与缩放比例始终完整可见。
            Text {
                id: statusFileNameLabel
                objectName: "statusFileNameLabel"
                visible: !root.controller.renderIndicatorVisible && root.controller.hasPhoto && root.controller.fileName.length > 0
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                Layout.minimumWidth: 0
                text: (statusPreviewSummary.visible ? "· " : "") + root.controller.fileName
                color: Theme.muted
                font.pixelSize: Theme.captionSize
                elide: Text.ElideMiddle
                verticalAlignment: Text.AlignVCenter
                HoverHandler { id: fileNameHover }
                ToolTip.visible: fileNameHover.hovered && truncated
                ToolTip.text: root.controller.fileName
            }

            Item {
                Layout.fillWidth: true
                visible: !statusFileNameLabel.visible
            }
        }

        // 右侧：Agent 入口（无框） + 保存状态 · 渲染后端 · 色彩管理入口（无框） + GPU 下拉框
        Button {
            id: agentPill
            objectName: "statusAgentPill"
            readonly property var ag: root.controller.agent
            readonly property bool activeTakeover: ag && ag.takeoverActive
            readonly property bool ipcReady: ag && ag.ipcRunning
            Layout.preferredHeight: 24
            leftPadding: 6
            rightPadding: 6
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            onClicked: root.agentPillClicked()

            Accessible.role: Accessible.Button
            Accessible.name: root.controller.trKey("Agent 窗口接管")

            contentItem: Row {
                spacing: 5
                Rectangle {
                    width: 6
                    height: 6
                    radius: 3
                    anchors.verticalCenter: parent.verticalCenter
                    color: agentPill.activeTakeover ? Theme.accent : (agentPill.ipcReady ? Theme.success : Theme.subtle)
                }
                Text {
                    objectName: "statusAgentLabel"
                    text: agentPill.activeTakeover
                          ? root.controller.trKey("Agent 接管中")
                          : (agentPill.ipcReady ? "Agent IPC" : root.controller.trKey("Agent 已停用"))
                    color: agentPill.activeTakeover ? Theme.accent : Theme.muted
                    font.pixelSize: Theme.captionSize
                    anchors.verticalCenter: parent.verticalCenter
                }
            }
            background: Rectangle {
                radius: Theme.radiusSmall
                color: agentPill.activeTakeover
                       ? Theme.selectedSurface
                       : (agentPill.hovered ? Theme.hoverSurface : "transparent")
            }

            ToolTip.visible: hovered
            ToolTip.delay: 450
            ToolTip.text: root.controller.trKey("Agent 窗口接管")
        }

        Text {
            objectName: "persistenceStatusLabel"
            readonly property string agentNotice: (root.controller.agent && root.controller.agent.statusNotice.length > 0)
                                                  ? root.controller.agent.statusNotice
                                                  : ""
            readonly property string exportText: root.controller.exportStatusMessage
            readonly property bool exportProgressOrDone: exportText === root.controller.trKey("正在导出…")
                || exportText.startsWith(root.controller.trKey("导出完成"))
            readonly property bool saveErrorWins: root.controller.saveError
                && root.controller.saveStatusText.length > 0
                && (exportText.length === 0 || exportProgressOrDone)
            visible: text.length > 0
            text: agentNotice.length > 0
                  ? agentNotice
                  : (saveErrorWins
                     ? root.controller.saveStatusText
                     : (exportText.length > 0
                        ? exportText
                        : (root.controller.saveStatusText.length > 0
                           ? root.controller.saveStatusText
                           : (root.controller.hasPhoto ? root.controller.trKey("已保存") : ""))))
            color: (root.controller.exporting && agentNotice.length === 0 && !saveErrorWins) ? Theme.accent : Theme.muted
            font.pixelSize: Theme.captionSize
            elide: Text.ElideRight
            Layout.maximumWidth: Math.max(220, root.width - 780)
            verticalAlignment: Text.AlignVCenter
            HoverHandler { id: statusHover }
            ToolTip.visible: statusHover.hovered && truncated
            ToolTip.text: text
        }

        Text {
            visible: root.controller.hasPhoto || root.controller.saveStatusText.length > 0
            text: "·"
            color: Theme.subtle
            font.pixelSize: Theme.captionSize
            verticalAlignment: Text.AlignVCenter
        }

        Text {
            objectName: "backendReadout"
            text: root.controller.backendName
            color: Theme.muted
            font.pixelSize: Theme.captionSize
            verticalAlignment: Text.AlignVCenter
        }

        Text {
            text: "·"
            color: Theme.subtle
            font.pixelSize: Theme.captionSize
            verticalAlignment: Text.AlignVCenter
        }

        Button {
            id: colorPill
            objectName: "statusColorProfilePill"
            readonly property bool proofing: root.controller.loupe && root.controller.loupe.softProofEnabled
            Layout.preferredHeight: 24
            leftPadding: 6
            rightPadding: 6
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            onClicked: root.colorPillClicked()

            Accessible.role: Accessible.Button
            Accessible.name: root.controller.trKey("显示色彩管理")

            contentItem: Row {
                spacing: 4
                EditorIcon {
                    visible: colorPill.proofing
                    width: 12
                    height: 12
                    anchors.verticalCenter: parent.verticalCenter
                    kind: "SoftProof"
                    color: Theme.accent
                }
                Text {
                    objectName: "statusColorProfileLabel"
                    text: root.controller.loupe ? root.controller.loupe.statusBarColorLabel : "sRGB"
                    color: colorPill.proofing ? Theme.accent : Theme.muted
                    font.pixelSize: Theme.captionSize
                    anchors.verticalCenter: parent.verticalCenter
                }
            }
            background: Rectangle {
                radius: Theme.radiusSmall
                color: colorPill.proofing
                       ? Theme.selectedSurface
                       : (colorPill.hovered ? Theme.hoverSurface : "transparent")
            }

            ToolTip.visible: hovered
            ToolTip.delay: 450
            ToolTip.text: root.controller.trKey("显示色彩管理")
        }

        Text {
            objectName: "hdrAsSdrLabel"
            visible: root.controller.isHdrPhoto
            text: "HDR → SDR"
            color: Theme.accent
            font.pixelSize: Theme.captionSize
            verticalAlignment: Text.AlignVCenter
            HoverHandler { id: hdrHover }
            ToolTip.visible: hdrHover.hovered
            ToolTip.delay: 450
            ToolTip.text: root.controller.trKey("HDR 照片，按 SDR 编辑和导出")
        }

        DarkComboBox {
            id: gpuCombo
            objectName: "gpuModeCombo"
            compact: true
            Layout.preferredWidth: 136
            Layout.preferredHeight: 26
            model: [
                root.controller.trKey("GPU 自动"),
                root.controller.trKey("仅 CPU"),
                root.controller.trKey("强制 GPU")
            ]
            Component.onCompleted: currentIndex = root.gpuModeToIndex(root.controller.gpuMode)
            onActivated: function(index) {
                root.controller.setGpuMode(root.indexToGpuMode(index))
            }

            Connections {
                target: root.controller
                function onGpuModeChanged() {
                    const targetIdx = root.gpuModeToIndex(root.controller.gpuMode)
                    if (gpuCombo.currentIndex !== targetIdx) {
                        gpuCombo.currentIndex = targetIdx
                    }
                }
            }

            popup: Popup {
                y: -height - 4
                width: gpuCombo.width
                padding: 4
                contentItem: ListView {
                    clip: true
                    implicitHeight: contentHeight
                    model: gpuCombo.popup.visible ? gpuCombo.delegateModel : null
                    currentIndex: gpuCombo.highlightedIndex
                }
                background: Rectangle {
                    radius: Theme.radiusControl
                    color: Theme.popupSurface
                    border.width: 1
                    border.color: Theme.outline
                }
            }
        }
    }
}
