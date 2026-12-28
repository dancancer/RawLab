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
        color: "#292c32"
        border.width: 1
        border.color: "#444449"
        radius: 6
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
                color: "#eeeef2"
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }
            Text {
                text: root.controller.fileName
                color: "#b1b1bc"
                font.family: "monospace"
                font.pixelSize: 10
                elide: Text.ElideMiddle
                Layout.maximumWidth: 160
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#444449" }

        Text {
            visible: root.mode === "sync"
            Layout.fillWidth: true
            text: root.controller.trKey("已选照片") + ": " + (root.wf ? root.wf.selectedPhotoCount : 0)
            color: "#f2ce48"
            font.pixelSize: 11
            font.weight: Font.Medium
        }

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("选择要复制的模块")
                color: "#b1b1bc"
                font.pixelSize: 11
            }
            Button {
                implicitHeight: 22; leftPadding: 8; rightPadding: 8; focusPolicy: Qt.NoFocus
                text: root.controller.trKey("全选")
                onClicked: if (root.wf) root.scopeState = root.wf.allModulesScope()
                contentItem: Text { text: parent.text; color: "#eeeef2"; font.pixelSize: 10; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 3; color: parent.hovered ? "#3a3c43" : "#212124"; border.width: 1; border.color: "#444449" }
            }
            Button {
                implicitHeight: 22; leftPadding: 8; rightPadding: 8; focusPolicy: Qt.NoFocus
                text: root.controller.trKey("默认")
                onClicked: if (root.wf) root.scopeState = root.wf.defaultCopyScope()
                contentItem: Text { text: parent.text; color: "#eeeef2"; font.pixelSize: 10; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 3; color: parent.hovered ? "#3a3c43" : "#212124"; border.width: 1; border.color: "#444449" }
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
                    checked: Boolean(root.scopeState[modelData.key])
                    focusPolicy: Qt.ClickFocus
                    onToggled: root.setModuleChecked(modelData.key, checked)
                    text: root.controller.trKey(modelData.label)
                    contentItem: Text {
                        leftPadding: 22
                        text: parent.text
                        color: "#eeeef2"
                        font.pixelSize: 11
                        elide: Text.ElideRight
                        verticalAlignment: Text.AlignVCenter
                    }
                    indicator: Rectangle {
                        implicitWidth: 15; implicitHeight: 15
                        y: (parent.height - height) / 2
                        radius: 3
                        color: parent.checked ? "#f2ce48" : "#212124"
                        border.width: 1
                        border.color: parent.checked ? "#f2ce48" : "#787882"
                        Text { anchors.centerIn: parent; visible: parent.parent.checked; text: "✓"; color: "#252110"; font.pixelSize: 10; font.bold: true }
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Item { Layout.fillWidth: true }
            Button {
                implicitHeight: 28; leftPadding: 14; rightPadding: 14; focusPolicy: Qt.ClickFocus
                text: root.controller.trKey("取消")
                onClicked: root.close()
                contentItem: Text { text: parent.text; color: "#eeeef2"; font.pixelSize: 12; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 4; color: parent.hovered ? "#3a3c43" : "#212124"; border.width: 1; border.color: "#444449" }
            }
            Button {
                objectName: "copyPasteScopeConfirmButton"
                implicitHeight: 28; leftPadding: 16; rightPadding: 16; focusPolicy: Qt.ClickFocus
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
                contentItem: Text { text: parent.text; color: parent.enabled ? "#252110" : "#888890"; font.pixelSize: 12; font.weight: Font.DemiBold; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 4; color: parent.enabled ? (parent.hovered ? "#f7da6b" : "#f2ce48") : "#3a3a3f" }
            }
        }
    }
}
