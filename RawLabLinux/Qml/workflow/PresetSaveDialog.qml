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
        color: "#292c32"
        border.width: 1
        border.color: "#444449"
        radius: 6
    }

    contentItem: ColumnLayout {
        spacing: 10

        Text {
            Layout.fillWidth: true
            text: root.controller.trKey("保存用户预设")
            color: "#eeeef2"
            font.pixelSize: 14
            font.weight: Font.DemiBold
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#444449" }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 4
            Text {
                text: root.controller.trKey("预设名称")
                color: "#b1b1bc"
                font.pixelSize: 11
            }
            TextField {
                id: nameField
                objectName: "presetSaveNameField"
                Layout.fillWidth: true
                Layout.preferredHeight: 30
                text: root.presetName
                placeholderText: root.controller.trKey("输入预设名称")
                placeholderTextColor: "#787882"
                color: "#eeeef2"
                font.pixelSize: 12
                onTextEdited: {
                    root.presetName = text
                    root.errorText = ""
                }
                background: Rectangle {
                    radius: 4
                    color: "#212124"
                    border.width: 1
                    border.color: parent.activeFocus ? "#f2ce48" : "#444449"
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
                color: "#f2ce48"
                font.pixelSize: 11
                verticalAlignment: Text.AlignVCenter
            }
            indicator: Rectangle {
                implicitWidth: 16; implicitHeight: 16
                y: (parent.height - height) / 2
                radius: 3
                color: parent.checked ? "#f2ce48" : "#212124"
                border.width: 1
                border.color: parent.checked ? "#f2ce48" : "#787882"
                Text { anchors.centerIn: parent; visible: parent.parent.checked; text: "✓"; color: "#252110"; font.pixelSize: 11; font.bold: true }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("包含模块")
                color: "#b1b1bc"
                font.pixelSize: 11
            }
            Button {
                implicitHeight: 22; leftPadding: 8; rightPadding: 8; focusPolicy: Qt.NoFocus
                text: root.controller.trKey("全选")
                onClicked: if (root.wf) root.scopeState = root.wf.allPresetModulesScope()
                contentItem: Text { text: parent.text; color: "#eeeef2"; font.pixelSize: 10; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 3; color: parent.hovered ? "#3a3c43" : "#212124"; border.width: 1; border.color: "#444449" }
            }
            Button {
                implicitHeight: 22; leftPadding: 8; rightPadding: 8; focusPolicy: Qt.NoFocus
                text: root.controller.trKey("默认")
                onClicked: if (root.wf) root.scopeState = root.wf.defaultPresetScope()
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

        Text {
            visible: root.errorText.length > 0
            Layout.fillWidth: true
            text: root.errorText
            color: "#ffb09b"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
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
                objectName: "presetSaveConfirmButton"
                implicitHeight: 28; leftPadding: 16; rightPadding: 16; focusPolicy: Qt.ClickFocus
                enabled: root.presetName.trim().length > 0 && (!root.nameExists || root.overwriteExisting)
                text: root.controller.trKey("保存")
                onClicked: {
                    if (root.wf.saveCurrentAsPreset(root.presetName, root.scopeState, root.overwriteExisting)) {
                        root.close()
                    } else {
                        root.errorText = root.wf.presetStatusMessage
                    }
                }
                contentItem: Text { text: parent.text; color: parent.enabled ? "#252110" : "#888890"; font.pixelSize: 12; font.weight: Font.DemiBold; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                background: Rectangle { radius: 4; color: parent.enabled ? (parent.hovered ? "#f7da6b" : "#f2ce48") : "#3a3a3f" }
            }
        }
    }
}
