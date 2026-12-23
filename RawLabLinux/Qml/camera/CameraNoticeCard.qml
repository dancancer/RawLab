import QtQuick
import QtQuick.Layouts
import RawLabLinux

// 一次失败和能动手做的步骤，或一句操作结果。
Rectangle {
    id: root
    objectName: "cameraNoticeCard"

    required property var link
    required property var strings
    readonly property bool isProblem: link && link.problem.length > 0

    visible: link && (link.problem.length > 0 || link.notice.length > 0)
    implicitHeight: content.implicitHeight + 20
    radius: 6
    color: isProblem ? "#33292a" : "#26302a"
    border.width: 1
    border.color: isProblem ? "#6b4a45" : "#3d5a45"

    RowLayout {
        id: content
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 10
        spacing: 10

        EditorIcon {
            Layout.alignment: Qt.AlignTop
            Layout.preferredWidth: 18
            Layout.preferredHeight: 18
            kind: root.isProblem ? "Clipping" : "Check"
            color: root.isProblem ? "#ffb09b" : "#7ee08f"
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 5

            Text {
                objectName: "cameraNoticeTitle"
                Layout.fillWidth: true
                text: root.link ? (root.isProblem ? root.link.problem : root.link.notice) : ""
                textFormat: Text.PlainText
                color: root.isProblem ? "#ffb09b" : "#c9efd0"
                font.pixelSize: 13
                font.weight: Font.Medium
                wrapMode: Text.WordWrap
                Accessible.role: Accessible.AlertMessage
                Accessible.name: text
            }

            Repeater {
                model: root.isProblem ? root.link.problemSteps : []
                delegate: RowLayout {
                    required property string modelData
                    Layout.fillWidth: true
                    spacing: 7
                    Text { Layout.alignment: Qt.AlignBaseline; text: "•"; color: "#b1b1bc"; font.pixelSize: 12 }
                    // 步骤里有命令，要能选中复制。
                    TextEdit {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignBaseline
                        text: modelData
                        color: "#d8d8e0"
                        font.pixelSize: 12
                        wrapMode: TextEdit.Wrap
                        readOnly: true
                        selectByMouse: true
                        selectionColor: "#4b5b78"
                    }
                }
            }
        }

        ToolbarIconButton {
            objectName: "cameraNoticeDismiss"
            Layout.alignment: Qt.AlignTop
            implicitWidth: 22
            implicitHeight: 22
            iconSize: 12
            iconKind: "Dismiss"
            tooltipText: root.strings.trKey("关闭")
            Accessible.name: tooltipText
            onClicked: root.link.dismissProblem()
        }
    }
}
