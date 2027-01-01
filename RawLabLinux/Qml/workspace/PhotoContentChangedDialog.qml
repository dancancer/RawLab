import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "photoContentChangedDialog"

    required property var controller
    readonly property var photoId: controller ? controller.photoIdentity : null

    width: 440
    modal: true
    focus: true
    closePolicy: Popup.NoAutoClose
    padding: 20

    onOpened: {
        applyRemainingCheck.checked = false
    }

    onClosed: {
        // 只有明确点“沿用”或“不沿用”才作数；弹窗因其他原因关闭当作没选，旧记录不动。
        if (root.photoId && root.photoId.decisionDialogOpen) {
            root.photoId.dismissDecisionDialog()
        }
    }

    Connections {
        target: root.photoId
        function onDecisionDialogChanged() {
            if (!root.photoId) return
            if (root.photoId.decisionDialogOpen && !root.opened) {
                root.open()
            } else if (!root.photoId.decisionDialogOpen && root.opened) {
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

        function isImeComposing() {
            const focused = root.contentItem && root.contentItem.Window.window
                ? root.contentItem.Window.window.activeFocusItem
                : null
            return Boolean(focused && focused.preeditText && focused.preeditText.length > 0)
        }

        Keys.onReturnPressed: function(event) {
            if (event.isAutoRepeat || isImeComposing()) return
            if (root.photoId && root.photoId.decisionDialogOpen) {
                root.photoId.keepPreviousAdjustments(!root.photoId.decisionDialogBatch && applyRemainingCheck.checked)
                event.accepted = true
            }
        }

        Keys.onEnterPressed: function(event) {
            if (event.isAutoRepeat || isImeComposing()) return
            if (root.photoId && root.photoId.decisionDialogOpen) {
                root.photoId.keepPreviousAdjustments(!root.photoId.decisionDialogBatch && applyRemainingCheck.checked)
                event.accepted = true
            }
        }

        Keys.onEscapePressed: function(event) {
            if (event.isAutoRepeat || isImeComposing()) return
            if (root.photoId && root.photoId.decisionDialogOpen) {
                root.photoId.dismissDecisionDialog()
                event.accepted = true
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            Rectangle {
                width: 30
                height: 30
                radius: 6
                color: "#29f2ce48"
                border.width: 1
                border.color: "#f2ce48"

                EditorIcon {
                    anchors.centerIn: parent
                    width: 16
                    height: 16
                    kind: "Info"
                    color: "#f2ce48"
                }
            }

            Text {
                objectName: "photoContentChangedTitle"
                Layout.fillWidth: true
                text: (root.photoId && root.photoId.decisionDialogBatch && root.photoId.decisionBatchCount > 1)
                    ? root.controller.trKey("有 {0} 张照片的内容变了").replace("{0}", String(root.photoId.decisionBatchCount))
                    : root.controller.trKey("沿用之前的调整？")
                color: "#f3f4f8"
                font.pixelSize: 15
                font.weight: Font.DemiBold
                wrapMode: Text.WordWrap
            }
        }

        Text {
            objectName: "photoContentChangedBody"
            Layout.fillWidth: true
            text: root.controller.trKey("这个位置的照片内容变了：可能被别的软件改写过，也可能换成了另一张照片。")
            color: "#b1b1bc"
            font.pixelSize: 12
            wrapMode: Text.WordWrap
            lineHeight: 1.4
        }

        CheckBox {
            id: applyRemainingCheck
            objectName: "applyToRemainingCheckbox"
            visible: !(root.photoId && root.photoId.decisionDialogBatch)
            checked: false
            focusPolicy: Qt.ClickFocus
            text: root.controller.trKey("其余照片也这样处理")
            contentItem: Text {
                leftPadding: 22
                text: parent.text
                color: "#eeeef2"
                font.pixelSize: 12
                verticalAlignment: Text.AlignVCenter
            }
            indicator: Rectangle {
                implicitWidth: 15
                implicitHeight: 15
                y: (parent.height - height) / 2
                radius: 3
                color: parent.checked ? "#f2ce48" : "#212124"
                border.width: 1
                border.color: parent.checked ? "#f2ce48" : "#787882"
                Text {
                    anchors.centerIn: parent
                    visible: parent.parent.checked
                    text: "✓"
                    color: "#252110"
                    font.pixelSize: 10
                    font.bold: true
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 4
            spacing: 10

            Item { Layout.fillWidth: true }

            Button {
                id: discardBtn
                objectName: "discardPreviousAdjustmentsButton"
                implicitHeight: 32
                leftPadding: 14
                rightPadding: 14
                focusPolicy: Qt.NoFocus
                onClicked: if (root.photoId) {
                    root.photoId.discardPreviousAdjustments(!root.photoId.decisionDialogBatch && applyRemainingCheck.checked)
                }

                contentItem: Text {
                    text: root.controller.trKey("不沿用")
                    color: "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.Medium
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 5
                    color: discardBtn.hovered ? "#42454f" : "#32353d"
                    border.width: 1
                    border.color: "#525560"
                }
            }

            Button {
                id: keepBtn
                objectName: "keepPreviousAdjustmentsButton"
                implicitHeight: 32
                leftPadding: 16
                rightPadding: 16
                focusPolicy: Qt.NoFocus
                onClicked: if (root.photoId) {
                    root.photoId.keepPreviousAdjustments(!root.photoId.decisionDialogBatch && applyRemainingCheck.checked)
                }

                contentItem: Text {
                    text: root.controller.trKey("沿用")
                    color: "#1b1c20"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 5
                    color: keepBtn.hovered ? "#f7da6e" : "#f2ce48"
                }
            }
        }
    }
}
