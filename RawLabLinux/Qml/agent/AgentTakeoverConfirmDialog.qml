import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "agentTakeoverConfirmDialog"

    required property var controller
    readonly property var agent: controller ? controller.agent : null

    width: 440
    modal: true
    focus: true
    closePolicy: Popup.NoAutoClose
    padding: 20

    function sourceBadgeLabel(kind) {
        if (kind === "agent_mcp") return "MCP Agent (agent_mcp)"
        if (kind === "agent_cli") return "CLI Agent (agent_cli)"
        if (kind === "agent_assistant") return "Darkroom Assistant (agent_assistant)"
        return kind || "Agent"
    }

    Connections {
        target: root.agent
        function onStateChanged() {
            if (!root.agent) return
            if (root.agent.confirmationPending && !root.opened) {
                root.open()
            } else if (!root.agent.confirmationPending && root.opened) {
                root.close()
            }
        }
    }

    Overlay.modal: Rectangle {
        color: "#aa111216"
    }

    background: Rectangle {
        color: "#25272d"
        border.width: 1
        border.color: "#f2ce48"
        radius: 8
    }

    contentItem: ColumnLayout {
        focus: root.opened
        spacing: 12
        Keys.onEscapePressed: {
            if (root.agent && root.agent.confirmationPending) {
                root.agent.denyPendingTakeover()
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            Rectangle {
                width: 32
                height: 32
                radius: 6
                color: "#29f2ce48"
                border.width: 1
                border.color: "#f2ce48"

                Text {
                    anchors.centerIn: parent
                    text: "AI"
                    color: "#f2ce48"
                    font.pixelSize: 12
                    font.weight: Font.Bold
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                Text {
                    objectName: "agentConfirmTitle"
                    Layout.fillWidth: true
                    text: root.controller.trKey("允许外部 Agent 接管当前窗口？")
                    color: "#f3f4f8"
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                    wrapMode: Text.WordWrap
                }

                Text {
                    objectName: "agentConfirmSourceBadge"
                    text: root.sourceBadgeLabel(root.agent ? root.agent.pendingSourceKind : "")
                    color: "#f2ce48"
                    font.family: "monospace"
                    font.pixelSize: 11
                }
            }

            Rectangle {
                objectName: "agentConfirmCountdownPill"
                implicitWidth: countdownText.implicitWidth + 14
                implicitHeight: 24
                radius: 12
                color: "#332a18"
                border.width: 1
                border.color: "#e5a93c"

                Text {
                    id: countdownText
                    anchors.centerIn: parent
                    text: (root.agent ? root.agent.pendingRemainingSeconds : 60) + "s"
                    color: "#f2ce48"
                    font.family: "monospace"
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: detailCol.implicitHeight + 18
            radius: 6
            color: "#1e2025"
            border.width: 1
            border.color: "#3b3e47"

            ColumnLayout {
                id: detailCol
                anchors.fill: parent
                anchors.margins: 9
                spacing: 6

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        text: root.controller.trKey("目标照片")
                        color: "#9a9ca8"
                        font.pixelSize: 11
                    }
                    Text {
                        objectName: "agentConfirmPhotoName"
                        Layout.fillWidth: true
                        text: (root.agent && root.agent.pendingPhotoName.length > 0)
                              ? root.agent.pendingPhotoName
                              : root.controller.fileName
                        color: "#eeeef2"
                        font.family: "monospace"
                        font.pixelSize: 11
                        elide: Text.ElideMiddle
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        Layout.alignment: Qt.AlignTop
                        text: root.controller.trKey("调色意图")
                        color: "#9a9ca8"
                        font.pixelSize: 11
                    }
                    Text {
                        objectName: "agentConfirmSourceNote"
                        Layout.fillWidth: true
                        text: (root.agent && root.agent.pendingSourceNote.length > 0)
                              ? root.agent.pendingSourceNote
                              : root.controller.trKey("请求应用调色修改")
                        color: "#eeeef2"
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                    }
                }
            }
        }

        Text {
            Layout.fillWidth: true
            text: root.controller.trKey("接管期间将自动创建接管前基准快照并锁定右侧调色参数，您仍可缩放平移、前后对比、查看直方图，并可随时点击停止接管。")
            color: "#b1b1bc"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
            lineHeight: 1.35
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 4
            spacing: 10

            Item { Layout.fillWidth: true }

            Button {
                id: denyBtn
                objectName: "denyAgentTakeoverButton"
                implicitHeight: 32
                leftPadding: 14
                rightPadding: 14
                focusPolicy: Qt.NoFocus
                onClicked: if (root.agent) root.agent.denyPendingTakeover()

                contentItem: Text {
                    text: root.controller.trKey("拒绝")
                    color: "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.Medium
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 5
                    color: denyBtn.hovered ? "#42454f" : "#32353d"
                    border.width: 1
                    border.color: "#525560"
                }
            }

            Button {
                id: allowBtn
                objectName: "allowAgentTakeoverButton"
                implicitHeight: 32
                leftPadding: 16
                rightPadding: 16
                focusPolicy: Qt.NoFocus
                onClicked: if (root.agent) root.agent.allowPendingTakeover()

                contentItem: Text {
                    text: root.controller.trKey("允许本次会话接管")
                    color: "#1b1c20"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 5
                    color: allowBtn.hovered ? "#f7da6e" : "#f2ce48"
                }
            }
        }
    }
}
