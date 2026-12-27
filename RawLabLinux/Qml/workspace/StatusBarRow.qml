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

    implicitHeight: 40
    color: "#303033"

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

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 1
        color: "#444449"
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        spacing: 14

        Row {
            spacing: 6
            Layout.alignment: Qt.AlignVCenter

            Rectangle {
                visible: root.controller.renderIndicatorVisible
                width: 6
                height: 6
                radius: 3
                anchors.verticalCenter: parent.verticalCenter
                color: "#f2ce48"
            }

            Text {
                text: root.controller.renderIndicatorVisible
                      ? root.controller.trKey("正在显影…")
                      : root.controller.trKey("就绪")
                color: root.controller.renderIndicatorVisible ? "#f2ce48" : "#eeeef2"
                font.pixelSize: 12
                font.weight: Font.Medium
                verticalAlignment: Text.AlignVCenter
            }
        }

        Text {
            text: (root.controller.imageWidth > 0 && root.controller.imageHeight > 0)
                  ? (root.controller.imageWidth + " × " + root.controller.imageHeight)
                  : "—"
            color: "#b1b1bc"
            font.family: "monospace"
            font.pixelSize: 11
            verticalAlignment: Text.AlignVCenter
        }

        Text {
            text: !root.controller.hasPhoto
                  ? "—"
                  : (root.controller.fitMode
                     ? root.controller.trKey("适合窗口")
                     : (Math.round(root.controller.zoomScale * 100) + "%"))
            color: "#b1b1bc"
            font.family: "monospace"
            font.pixelSize: 11
            verticalAlignment: Text.AlignVCenter
        }

        Item {
            Layout.fillWidth: true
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
                        : root.controller.saveStatusText))
            color: (root.controller.exporting && agentNotice.length === 0 && !saveErrorWins) ? "#f2ce48" : "#b1b1bc"
            font.pixelSize: 11
            elide: Text.ElideRight
            // 窗口够宽就把整句话放下；其余各项合起来不到 760
            Layout.maximumWidth: Math.max(260, root.width - 760)
            verticalAlignment: Text.AlignVCenter
            // 出错原因里常带文件路径，放不下时悬停看全文
            HoverHandler { id: statusHover }
            ToolTip.visible: statusHover.hovered && truncated
            ToolTip.text: text
        }

        Button {
            id: agentPill
            objectName: "statusAgentPill"
            readonly property var ag: root.controller.agent
            readonly property bool activeTakeover: ag && ag.takeoverActive
            readonly property bool ipcReady: ag && ag.ipcRunning
            Layout.preferredHeight: 24
            leftPadding: 7
            rightPadding: 7
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            onClicked: root.agentPillClicked()

            contentItem: Row {
                spacing: 5
                Rectangle {
                    width: 7
                    height: 7
                    radius: 4
                    anchors.verticalCenter: parent.verticalCenter
                    color: agentPill.activeTakeover ? "#f2ce48" : (agentPill.ipcReady ? "#3ecf8e" : "#777985")
                }
                Text {
                    objectName: "statusAgentLabel"
                    text: agentPill.activeTakeover
                          ? root.controller.trKey("Agent 接管中")
                          : (agentPill.ipcReady ? "Agent IPC" : root.controller.trKey("Agent 已停用"))
                    color: agentPill.activeTakeover ? "#f2ce48" : "#eeeef2"
                    font.family: "monospace"
                    font.pixelSize: 11
                    anchors.verticalCenter: parent.verticalCenter
                }
            }
            background: Rectangle {
                radius: 4
                color: agentPill.activeTakeover ? "#2ef2ce48" : (agentPill.hovered ? "#3a3c43" : "#212124")
                border.width: 1
                border.color: agentPill.activeTakeover ? "#f2ce48" : "#444449"
            }

            ToolTip.visible: hovered
            ToolTip.delay: 450
            ToolTip.text: root.controller.trKey("Agent 窗口接管")
        }

        Button {
            id: colorPill
            objectName: "statusColorProfilePill"
            readonly property bool proofing: root.controller.loupe && root.controller.loupe.softProofEnabled
            Layout.preferredHeight: 24
            leftPadding: 7
            rightPadding: 7
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            onClicked: root.colorPillClicked()

            contentItem: Row {
                spacing: 5
                EditorIcon {
                    width: 13
                    height: 13
                    anchors.verticalCenter: parent.verticalCenter
                    kind: colorPill.proofing ? "SoftProof" : "ColorProfile"
                    color: colorPill.proofing ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    objectName: "statusColorProfileLabel"
                    text: root.controller.loupe ? root.controller.loupe.statusBarColorLabel : "sRGB"
                    color: colorPill.proofing ? "#f2ce48" : "#eeeef2"
                    font.family: "monospace"
                    font.pixelSize: 11
                    anchors.verticalCenter: parent.verticalCenter
                }
            }
            background: Rectangle {
                radius: 4
                color: colorPill.proofing ? "#21f2ce48" : (colorPill.hovered ? "#3a3c43" : "#212124")
                border.width: 1
                border.color: colorPill.proofing ? "#f2ce48" : "#444449"
            }

            ToolTip.visible: hovered
            ToolTip.delay: 450
            ToolTip.text: root.controller.trKey("显示色彩管理")
        }

        Text {
            objectName: "backendReadout"
            text: root.controller.backendName
            color: "#b1b1bc"
            font.family: "monospace"
            font.pixelSize: 11
            verticalAlignment: Text.AlignVCenter
        }

        Text {
            objectName: "hdrAsSdrLabel"
            visible: root.controller.isHdrPhoto
            text: "HDR → SDR"
            color: "#f2ce48"
            font.family: "monospace"
            font.pixelSize: 11
            verticalAlignment: Text.AlignVCenter
            HoverHandler { id: hdrHover }
            ToolTip.visible: hdrHover.hovered
            ToolTip.delay: 450
            ToolTip.text: root.controller.trKey("HDR 照片，按 SDR 编辑和导出")
        }

        ComboBox {
            id: gpuCombo
            objectName: "gpuModeCombo"
            Layout.preferredWidth: 142
            Layout.preferredHeight: 26
            focusPolicy: Qt.NoFocus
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

            contentItem: Text {
                leftPadding: 8
                rightPadding: 22
                text: gpuCombo.displayText
                color: "#eeeef2"
                font.pixelSize: 11
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
            }

            indicator: EditorIcon {
                x: gpuCombo.width - width - 6
                y: (gpuCombo.height - height) / 2
                width: 12
                height: 12
                kind: "ChevronDown"
                color: "#b1b1bc"
            }

            background: Rectangle {
                radius: 4
                color: gpuCombo.hovered ? "#2a2b30" : "#212124"
                border.width: 1
                border.color: gpuCombo.popup.visible ? "#f2ce48" : "#444449"
            }

            delegate: ItemDelegate {
                width: Math.max(0, gpuCombo.width - 8)
                height: 28
                highlighted: gpuCombo.highlightedIndex === index
                contentItem: Text {
                    text: modelData
                    color: highlighted ? "#f2ce48" : "#eeeef2"
                    font.pixelSize: 11
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                }
                background: Rectangle {
                    color: highlighted ? "#41454d" : "transparent"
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
                    radius: 5
                    color: "#292c32"
                    border.width: 1
                    border.color: "#444449"
                }
            }
        }
    }
}
