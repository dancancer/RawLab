import QtQuick
import QtQuick.Layouts
import RawLabLinux

// 失败和能动手做的步骤、或操作的结果，每件事一张卡片，各自关闭。
ColumnLayout {
    id: root
    objectName: "cameraNotices"

    required property var link
    required property var strings
    readonly property bool hasNotices: link && link.notices.length > 0

    visible: hasNotices
    spacing: 8

    Repeater {
        model: root.link ? root.link.notices : []
        delegate: Rectangle {
            id: card
            objectName: "cameraNoticeCard"
            required property var modelData
            readonly property bool isProblem: modelData.tone === "problem"
            readonly property bool isDone: modelData.tone === "done"

            Layout.fillWidth: true
            implicitHeight: content.implicitHeight + 20
            radius: 6
            color: isProblem ? "#33292a" : (isDone ? "#26302a" : "#26282d")
            border.width: 1
            border.color: isProblem ? "#6b4a45" : (isDone ? "#3d5a45" : "#444449")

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
                    kind: card.isProblem ? "Clipping" : (card.isDone ? "Check" : "Info")
                    color: card.isProblem ? "#ffb09b" : (card.isDone ? "#7ee08f" : "#b1b1bc")
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 5

                    Text {
                        objectName: "cameraNoticeTitle"
                        Layout.fillWidth: true
                        text: card.modelData.title
                        textFormat: Text.PlainText
                        color: card.isProblem ? "#ffb09b" : (card.isDone ? "#c9efd0" : "#eeeef2")
                        font.pixelSize: 13
                        font.weight: Font.Medium
                        wrapMode: Text.WordWrap
                        Accessible.role: Accessible.AlertMessage
                        Accessible.name: text
                    }

                    Repeater {
                        model: card.modelData.steps
                        delegate: RowLayout {
                            required property string modelData
                            Layout.fillWidth: true
                            spacing: 7
                            Text { Layout.alignment: Qt.AlignBaseline; text: "•"; color: "#b1b1bc"; font.pixelSize: 12 }
                            // 步骤里有命令和文件名，要能选中复制。
                            TextEdit {
                                Layout.fillWidth: true
                                Layout.alignment: Qt.AlignBaseline
                                text: modelData
                                textFormat: TextEdit.PlainText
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
                    onClicked: root.link.dismissNotice(card.modelData.kind)
                }
            }
        }
    }
}
