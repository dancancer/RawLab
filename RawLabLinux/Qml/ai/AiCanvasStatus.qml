import QtQuick
import QtQuick.Layouts
import RawLabLinux

// 照片要求 AI 但结果没就绪时，画面会停在上一帧或空白，这里说明原因并给出下一步。
Rectangle {
    id: root
    objectName: "aiCanvasStatus"

    required property var controller
    readonly property var ai: controller.ai
    signal manageModelRequested()

    width: Math.min(420, parent ? parent.width - 32 : 420)
    implicitHeight: column.implicitHeight + 28
    radius: 8
    color: "#f023252a"
    border.width: 1
    border.color: ai.failed ? "#ffb09b" : "#4a4d57"

    ColumnLayout {
        id: column
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 14
        spacing: 8

        Text {
            Layout.fillWidth: true
            text: root.controller.trKey(root.ai.failed ? "AI 降噪失败" : "AI 降噪")
            color: "#f2f3f7"
            font.pixelSize: 13
            font.weight: Font.DemiBold
            horizontalAlignment: Text.AlignHCenter
        }
        Text {
            objectName: "aiCanvasStatusText"
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            text: root.ai.photoStatusText
            color: root.ai.failed ? "#ffb09b" : "#c8cbd4"
            font.pixelSize: 12
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignHCenter
        }
        AiProgressBar {
            Layout.fillWidth: true
            visible: root.ai.working
            progress: root.ai.progress
        }
        // 最多同时出现两个按钮；译文较长、一行放不下时改成上下排列。
        GridLayout {
            id: actions
            readonly property real oneRowWidth: {
                let total = 0
                for (const child of children) if (child.visible) total += child.implicitWidth + columnSpacing
                return total - columnSpacing
            }
            Layout.alignment: Qt.AlignHCenter
            columns: oneRowWidth <= column.width ? 4 : 1
            columnSpacing: 6
            rowSpacing: 6
            AiActionButton {
                Layout.alignment: Qt.AlignHCenter
                objectName: "aiCanvasCancelButton"
                visible: root.ai.phase === AiDenoiseController.Preparing
                text: root.controller.trKey("取消")
                onClicked: root.ai.cancelPrepare()
            }
            AiActionButton {
                Layout.alignment: Qt.AlignHCenter
                objectName: "aiCanvasRetryButton"
                primary: true
                visible: root.ai.canRetry
                text: root.controller.trKey("重试")
                onClicked: root.ai.retry()
            }
            AiActionButton {
                Layout.alignment: Qt.AlignHCenter
                objectName: "aiCanvasManageButton"
                primary: true
                visible: root.ai.canInstall
                text: root.controller.trKey("AI 降噪模型管理")
                onClicked: root.manageModelRequested()
            }
            AiActionButton {
                Layout.alignment: Qt.AlignHCenter
                objectName: "aiCanvasTurnOffButton"
                visible: root.ai.phase !== AiDenoiseController.Preparing
                text: root.controller.trKey("关闭 AI 降噪")
                onClicked: root.ai.setEnabled(false)
            }
        }
    }
}
