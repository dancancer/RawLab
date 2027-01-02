import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "copyPasteScopeDialog"

    required property var controller
    readonly property var wf: root.controller ? root.controller.workflow : null

    property string mode: "copy"  // "copy" | "sync"
    property var scopeState: ({
        looks: true, light: true, curve: true, wb: true, color: true,
        detail: true, effects: true, geometry: false, optics: false,
        localMasks: false, spotHeal: false
    })

    readonly property var moduleList: [
        { key: "looks", label: "外观与胶片" },
        { key: "light", label: "光线" },
        { key: "curve", label: "色调曲线" },
        { key: "wb", label: "白平衡" },
        { key: "color", label: "色彩与分级" },
        { key: "detail", label: "细节与降噪" },
        { key: "effects", label: "效果与光学" },
        { key: "geometry", label: "几何裁切" },
        { key: "optics", label: "镜头校正" },
        { key: "localMasks", label: "局部蒙版" },
        { key: "spotHeal", label: "污点修复" }
    ]

    width: 420
    modal: true
    focus: true
    padding: 16
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    function openForCopy() {
        mode = "copy"
        if (root.wf) scopeState = root.wf.defaultCopyScope()
        open()
    }

    function openForSync() {
        mode = "sync"
        if (root.wf) scopeState = root.wf.defaultCopyScope()
        open()
    }

    function setModuleChecked(key, checked) {
        const next = Object.assign({}, scopeState)
        next[key] = checked
        scopeState = next
    }

    background: Rectangle {
        color: Theme.popupSurface
        border.width: 1
        border.color: Theme.outline
        radius: Theme.radiusPopup
    }

    contentItem: ColumnLayout {
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.mode === "sync"
                    ? root.controller.trKey("同步调整至所选照片")
                    : root.controller.trKey("复制调整参数")
                color: Theme.foreground
                font.pixelSize: Theme.titleSize
                font.weight: Font.DemiBold
            }
            Text {
                text: root.controller.fileName
                color: Theme.muted
                font.family: "monospace"
                font.pixelSize: Theme.captionSize
                elide: Text.ElideMiddle
                Layout.maximumWidth: 160
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.divider }

        Text {
            visible: root.mode === "sync"
            Layout.fillWidth: true
            text: root.controller.trKey("已选照片") + ": " + (root.wf ? root.wf.selectedPhotoCount : 0)
            color: Theme.accent
            font.pixelSize: Theme.captionSize
            font.weight: Font.Medium
        }

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("选择要复制的模块")
                color: Theme.muted
                font.pixelSize: Theme.captionSize
            }
            FlatButton {
                compact: true; implicitHeight: 24
                text: root.controller.trKey("全选")
                onClicked: if (root.wf) root.scopeState = root.wf.allModulesScope()
            }
            FlatButton {
                compact: true; implicitHeight: 24
                text: root.controller.trKey("默认")
                onClicked: if (root.wf) root.scopeState = root.wf.defaultCopyScope()
            }
        }

        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: 8
            rowSpacing: 4

            Repeater {
                model: root.moduleList
                delegate: CheckBox {
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    checked: Boolean(root.scopeState[modelData.key])
                    focusPolicy: Qt.ClickFocus
                    onToggled: root.setModuleChecked(modelData.key, checked)
                    text: root.controller.trKey(modelData.label)
                    contentItem: Text {
                        leftPadding: 22
                        text: parent.text
                        color: Theme.foreground
                        font.pixelSize: Theme.bodySize
                        elide: Text.ElideRight
                        verticalAlignment: Text.AlignVCenter
                    }
                    indicator: Rectangle {
                        implicitWidth: 15; implicitHeight: 15
                        y: (parent.height - height) / 2
                        radius: Theme.radiusPreview
                        color: parent.checked ? Theme.accent : Theme.inputSurface
                        border.width: 1
                        border.color: parent.checked ? Theme.accent : Theme.subtle
                        Text { anchors.centerIn: parent; visible: parent.parent.checked; text: "✓"; color: Theme.accentText; font.pixelSize: 10; font.bold: true }
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Item { Layout.fillWidth: true }
            FlatButton {
                implicitHeight: 30; leftPadding: 14; rightPadding: 14; focusPolicy: Qt.ClickFocus
                text: root.controller.trKey("取消")
                onClicked: root.close()
            }
            FlatButton {
                objectName: "copyPasteScopeConfirmButton"
                primary: true
                implicitHeight: 30; leftPadding: 16; rightPadding: 16; focusPolicy: Qt.ClickFocus
                enabled: root.controller.hasPhoto
                text: root.mode === "sync"
                    ? root.controller.trKey("同步")
                    : root.controller.trKey("复制")
                onClicked: {
                    if (!root.wf) return
                    if (root.mode === "sync") {
                        root.wf.syncCurrentToSelectedPhotos(root.scopeState)
                    } else {
                        root.wf.copyCurrentAdjustments(root.scopeState)
                    }
                    root.close()
                }
            }
        }
    }
}
