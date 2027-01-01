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
    padding: 18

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
        color: Theme.popupSurface
        border.width: 1
        border.color: Theme.outline
        radius: Theme.radiusPopup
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
                Layout.preferredWidth: 30
                Layout.preferredHeight: 30
                radius: Theme.radiusControl
                color: Theme.selectedSurface

                EditorIcon {
                    anchors.centerIn: parent
                    width: 16
                    height: 16
                    kind: "Info"
                    color: Theme.accent
                }
            }

            Text {
                objectName: "photoContentChangedTitle"
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: (root.photoId && root.photoId.decisionDialogBatch && root.photoId.decisionBatchCount > 1)
                    ? root.controller.trKey("有 {0} 张照片的内容变了").replace("{0}", String(root.photoId.decisionBatchCount))
                    : root.controller.trKey("沿用之前的调整？")
                color: Theme.foreground
                font.pixelSize: Theme.titleSize
                font.weight: Font.DemiBold
                wrapMode: Text.WordWrap
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.divider
        }

        Text {
            objectName: "photoContentChangedBody"
            Layout.fillWidth: true
            text: root.controller.trKey("这个位置的照片内容变了：可能被别的软件改写过，也可能换成了另一张照片。")
            color: Theme.muted
            font.pixelSize: Theme.bodySize
            wrapMode: Text.WordWrap
            lineHeight: 1.4
        }

        CheckBox {
            id: applyRemainingCheck
            objectName: "applyToRemainingCheckbox"
            Layout.fillWidth: true
            visible: !(root.photoId && root.photoId.decisionDialogBatch)
            checked: false
            focusPolicy: Qt.ClickFocus
            text: root.controller.trKey("其余照片也这样处理")
            contentItem: Text {
                leftPadding: 22
                text: parent.text
                color: Theme.foreground
                font.pixelSize: Theme.bodySize
                wrapMode: Text.WordWrap
                verticalAlignment: Text.AlignVCenter
            }
            indicator: Rectangle {
                implicitWidth: 15
                implicitHeight: 15
                y: (parent.height - height) / 2
                radius: Theme.radiusPreview
                color: parent.checked ? Theme.accent : Theme.inputSurface
                border.width: 1
                border.color: parent.checked ? Theme.accent : Theme.subtle
                Text {
                    anchors.centerIn: parent
                    visible: parent.parent.checked
                    text: "✓"
                    color: Theme.accentText
                    font.pixelSize: Theme.smallSize
                    font.bold: true
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 4
            spacing: 8

            Item { Layout.fillWidth: true }

            FlatButton {
                id: discardBtn
                objectName: "discardPreviousAdjustmentsButton"
                implicitHeight: 30
                leftPadding: 14
                rightPadding: 14
                focusPolicy: Qt.NoFocus
                text: root.controller.trKey("不沿用")
                onClicked: if (root.photoId) {
                    root.photoId.discardPreviousAdjustments(!root.photoId.decisionDialogBatch && applyRemainingCheck.checked)
                }
            }

            FlatButton {
                id: keepBtn
                objectName: "keepPreviousAdjustmentsButton"
                primary: true
                implicitHeight: 30
                leftPadding: 18
                rightPadding: 18
                focusPolicy: Qt.NoFocus
                text: root.controller.trKey("沿用")
                onClicked: if (root.photoId) {
                    root.photoId.keepPreviousAdjustments(!root.photoId.decisionDialogBatch && applyRemainingCheck.checked)
                }
            }
        }
    }
}
