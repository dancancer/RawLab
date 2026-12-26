import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "agentSettingsPopup"

    required property var controller
    readonly property var agent: controller ? controller.agent : null

    width: 410
    modal: false
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    padding: 16

    background: Rectangle {
        color: "#26282e"
        border.width: 1
        border.color: "#4a4d57"
        radius: 8
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("Agent 窗口接管")
                color: "#f2f3f7"
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }

            Rectangle {
                objectName: "agentIpcStatusBadge"
                implicitWidth: statusBadgeText.implicitWidth + 14
                implicitHeight: 22
                radius: 11
                color: (root.agent && root.agent.takeoverActive)
                       ? "#33f2ce48"
                       : ((root.agent && root.agent.ipcRunning) ? "#263ecf8e" : "#2e3138")
                border.width: 1
                border.color: (root.agent && root.agent.takeoverActive)
                              ? "#f2ce48"
                              : ((root.agent && root.agent.ipcRunning) ? "#3ecf8e" : "#555863")

                Text {
                    id: statusBadgeText
                    anchors.centerIn: parent
                    text: (root.agent && root.agent.takeoverActive)
                          ? root.controller.trKey("接管中")
                          : ((root.agent && root.agent.ipcRunning)
                             ? root.controller.trKey("IPC 就绪")
                             : root.controller.trKey("已停用"))
                    color: (root.agent && root.agent.takeoverActive)
                           ? "#f2ce48"
                           : ((root.agent && root.agent.ipcRunning) ? "#6fe8b2" : "#9a9ca8")
                    font.pixelSize: 11
                    font.weight: Font.Medium
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                Text {
                    text: root.controller.trKey("允许外部 Agent 窗口接管")
                    color: "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.Medium
                }
                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("通过本机 Unix 套接字 (0700/0600) 与 sony2fuji / rawlab_mcp 联动")
                    color: "#9a9ca8"
                    font.pixelSize: 11
                    wrapMode: Text.WordWrap
                }
            }

            DarkSwitch {
                objectName: "agentTakeoverEnableSwitch"
                checkedState: root.agent ? root.agent.externalTakeoverEnabled : false
                onToggled: if (root.agent) root.agent.setExternalTakeoverEnabled(checked)
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: metaCol.implicitHeight + 14
            radius: 6
            color: "#1e2025"
            border.width: 1
            border.color: "#3b3e47"

            ColumnLayout {
                id: metaCol
                anchors.fill: parent
                anchors.margins: 7
                spacing: 4

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        text: root.controller.trKey("窗口标识")
                        color: "#9a9ca8"
                        font.pixelSize: 11
                    }
                    Text {
                        objectName: "agentWindowIdReadout"
                        Layout.fillWidth: true
                        text: root.agent ? root.agent.windowId : "—"
                        color: "#f2ce48"
                        font.family: "monospace"
                        font.pixelSize: 11
                        elide: Text.ElideMiddle
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        text: root.controller.trKey("协议版本")
                        color: "#9a9ca8"
                        font.pixelSize: 11
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "agent-ipc-v1 · JSON-RPC 2.0 (NDJSON)"
                        color: "#d4d6de"
                        font.family: "monospace"
                        font.pixelSize: 11
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            visible: root.agent && (root.agent.takeoverActive || root.agent.recentBannerVisible)

            Button {
                objectName: "agentPopupStopButton"
                visible: root.agent && root.agent.takeoverActive
                implicitHeight: 28
                leftPadding: 12
                rightPadding: 12
                focusPolicy: Qt.NoFocus
                onClicked: if (root.agent) root.agent.stopActiveTakeover()
                contentItem: Text {
                    text: root.controller.trKey("停止接管")
                    color: "#ffffff"
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }
                background: Rectangle {
                    radius: 4
                    color: parent.hovered ? "#d94f4f" : "#c03f3f"
                }
            }

            Button {
                objectName: "agentPopupRestoreButton"
                visible: root.agent && !root.agent.takeoverActive && root.agent.recentBannerVisible
                implicitHeight: 28
                leftPadding: 12
                rightPadding: 12
                focusPolicy: Qt.NoFocus
                onClicked: if (root.agent) root.agent.restoreBeforeAgentEdit()
                contentItem: Text {
                    text: root.controller.trKey("恢复接管前基准")
                    color: "#1b1c20"
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }
                background: Rectangle {
                    radius: 4
                    color: parent.hovered ? "#7ce0d5" : "#5ad1c4"
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("操作步骤记录")
                color: "#c8cbd4"
                font.pixelSize: 11
                font.weight: Font.DemiBold
            }
            Button {
                visible: root.agent && root.agent.stepsModel.length > 0
                implicitHeight: 22
                leftPadding: 8
                rightPadding: 8
                focusPolicy: Qt.NoFocus
                onClicked: if (root.agent) root.agent.clearStepLog()
                contentItem: Text {
                    text: root.controller.trKey("清空")
                    color: "#b1b1bc"
                    font.pixelSize: 11
                }
                background: Rectangle {
                    radius: 3
                    color: parent.hovered ? "#3a3d45" : "transparent"
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 150
            radius: 6
            color: "#1c1e22"
            border.width: 1
            border.color: "#383b44"
            clip: true

            Text {
                anchors.centerIn: parent
                visible: !root.agent || root.agent.stepsModel.length === 0
                text: root.controller.trKey("暂无 Agent 调色步骤记录")
                color: "#7b7e8a"
                font.pixelSize: 11
            }

            ListView {
                id: stepList
                objectName: "agentStepsListView"
                anchors.fill: parent
                anchors.margins: 6
                spacing: 6
                clip: true
                model: root.agent ? root.agent.stepsModel : []

                delegate: Rectangle {
                    required property var modelData
                    width: stepList.width
                    height: stepCol.implicitHeight + 12
                    radius: 5
                    color: "#252830"
                    border.width: 1
                    border.color: modelData.status === "failed" ? "#a64c4c" : "#3a3d47"

                    ColumnLayout {
                        id: stepCol
                        anchors.fill: parent
                        anchors.margins: 6
                        spacing: 2

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Text {
                                text: "#" + modelData.stepIndex
                                color: "#f2ce48"
                                font.family: "monospace"
                                font.pixelSize: 11
                                font.weight: Font.Bold
                            }
                            Text {
                                Layout.fillWidth: true
                                text: modelData.title
                                color: "#eeeef2"
                                font.pixelSize: 11
                                font.weight: Font.Medium
                                elide: Text.ElideRight
                            }
                            Text {
                                text: modelData.timestampText
                                color: "#8e919e"
                                font.family: "monospace"
                                font.pixelSize: 10
                            }
                        }

                        Text {
                            objectName: "agentStepDetail"
                            Layout.fillWidth: true
                            visible: modelData.detail && modelData.detail.length > 0
                            text: modelData.detail
                            color: modelData.status === "failed" ? "#ff9b9b" : "#9ea1ae"
                            font.family: "monospace"
                            font.pixelSize: 10
                            wrapMode: Text.Wrap
                            maximumLineCount: 3
                            elide: Text.ElideRight
                        }
                    }
                }
            }
        }
    }
}
