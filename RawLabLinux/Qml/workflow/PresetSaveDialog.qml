import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "presetSaveDialog"

    required property var controller
    readonly property var wf: root.controller ? root.controller.workflow : null

    property string presetName: ""
    property bool overwriteExisting: false
    property var scopeState: ({
        looks: true, light: true, curve: true, wb: true, color: true,
        detail: true, effects: true, geometry: false, optics: false,
        localMasks: false, spotHeal: false
    })
    property string errorText: ""

    readonly property bool nameExists: root.wf ? root.wf.presetNameExists(presetName) : false
    readonly property var moduleList: [
        { key: "looks", label: "外观与胶片" },
        { key: "light", label: "光线" },
        { key: "curve", label: "色调曲线" },
        { key: "wb", label: "白平衡" },
        { key: "color", label: "色彩与分级" },
        { key: "detail", label: "细节与降噪" },
        { key: "effects", label: "效果与光学" },
        { key: "geometry", label: "几何裁切" },
        { key: "optics", label: "镜头校正" }
    ]

    width: 420
    modal: true
    focus: true
    padding: 16
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    function openForNewPreset() {
        presetName = ""
        overwriteExisting = false
        errorText = ""
        scopeState = root.wf ? root.wf.defaultPresetScope() : scopeState
        open()
        nameField.forceActiveFocus()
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

        Text {
            Layout.fillWidth: true
            text: root.controller.trKey("保存用户预设")
            color: Theme.foreground
            font.pixelSize: Theme.titleSize
            font.weight: Font.DemiBold
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.divider }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 4
            Text {
                text: root.controller.trKey("预设名称")
                color: Theme.muted
                font.pixelSize: Theme.captionSize
            }
            TextField {
                id: nameField
                objectName: "presetSaveNameField"
                Layout.fillWidth: true
                Layout.preferredHeight: 30
                text: root.presetName
                placeholderText: root.controller.trKey("输入预设名称")
                placeholderTextColor: Theme.subtle
                color: Theme.foreground
                font.pixelSize: Theme.bodySize
                onTextEdited: {
                    root.presetName = text
                    root.errorText = ""
                }
                background: Rectangle {
                    radius: Theme.radiusControl
                    color: Theme.inputSurface
                    border.width: parent.activeFocus ? 1 : 0
                    border.color: Theme.accent
                }
            }
        }

        CheckBox {
            visible: root.nameExists
            checked: root.overwriteExisting
            onToggled: root.overwriteExisting = checked
            text: root.controller.trKey("覆盖同名预设")
            contentItem: Text {
                leftPadding: 24
                text: parent.text
                color: Theme.accent
                font.pixelSize: Theme.captionSize
                verticalAlignment: Text.AlignVCenter
            }
            indicator: Rectangle {
                implicitWidth: 16; implicitHeight: 16
                y: (parent.height - height) / 2
                radius: Theme.radiusPreview
                color: parent.checked ? Theme.accent : Theme.inputSurface
                border.width: 1
                border.color: parent.checked ? Theme.accent : Theme.subtle
                Text { anchors.centerIn: parent; visible: parent.parent.checked; text: "✓"; color: Theme.accentText; font.pixelSize: Theme.captionSize; font.bold: true }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("包含模块")
                color: Theme.muted
                font.pixelSize: Theme.captionSize
            }
            FlatButton {
                compact: true; implicitHeight: 24
                text: root.controller.trKey("全选")
                onClicked: if (root.wf) root.scopeState = root.wf.allPresetModulesScope()
            }
            FlatButton {
                compact: true; implicitHeight: 24
                text: root.controller.trKey("默认")
                onClicked: if (root.wf) root.scopeState = root.wf.defaultPresetScope()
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

        Text {
            visible: root.errorText.length > 0
            Layout.fillWidth: true
            text: root.errorText
            color: Theme.danger
            font.pixelSize: Theme.captionSize
            wrapMode: Text.WordWrap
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
                objectName: "presetSaveConfirmButton"
                primary: true
                implicitHeight: 30; leftPadding: 16; rightPadding: 16; focusPolicy: Qt.ClickFocus
                enabled: root.presetName.trim().length > 0 && (!root.nameExists || root.overwriteExisting)
                text: root.controller.trKey("保存")
                onClicked: {
                    if (root.wf.saveCurrentAsPreset(root.presetName, root.scopeState, root.overwriteExisting)) {
                        root.close()
                    } else {
                        root.errorText = root.wf.presetStatusMessage
                    }
                }
            }
        }
    }
}
