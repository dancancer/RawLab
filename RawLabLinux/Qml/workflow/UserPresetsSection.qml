import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "userPresetsSection"

    required property var controller
    readonly property var wf: root.controller ? root.controller.workflow : null
    property bool expanded: true
    property string renamingId: ""
    property string renamingText: ""

    signal savePresetRequested()
    signal focusFinished()

    spacing: 6

    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Button {
            Layout.fillWidth: true
            implicitHeight: 24
            padding: 0
            focusPolicy: Qt.NoFocus
            onClicked: root.expanded = !root.expanded
            contentItem: RowLayout {
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("用户预设") + " (" + (root.wf ? root.wf.presetCount : 0) + ")"
                    color: "#b1b1bc"
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                    verticalAlignment: Text.AlignVCenter
                }
                EditorIcon {
                    Layout.preferredWidth: 12
                    Layout.preferredHeight: 12
                    kind: "ChevronDown"
                    rotation: root.expanded ? 0 : -90
                    color: "#b1b1bc"
                }
            }
            background: Rectangle { color: "transparent" }
        }

        Button {
            objectName: "saveUserPresetButton"
            implicitHeight: 22
            leftPadding: 8
            rightPadding: 8
            enabled: root.controller.hasPhoto
            focusPolicy: Qt.NoFocus
            onClicked: root.savePresetRequested()
            contentItem: Text {
                text: "+ " + root.controller.trKey("保存预设")
                color: parent.enabled ? "#252110" : "#787882"
                font.pixelSize: 10
                font.weight: Font.DemiBold
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 4
                color: parent.enabled ? (parent.hovered ? "#f7da6b" : "#f2ce48") : "#2b2d33"
            }
        }
    }

    ColumnLayout {
        Layout.fillWidth: true
        visible: root.expanded
        spacing: 4

        Text {
            visible: !root.wf || root.wf.presetCount === 0
            Layout.fillWidth: true
            text: root.controller.trKey("暂无用户预设")
            color: "#848490"
            font.pixelSize: 10
            leftPadding: 4
        }

        Repeater {
            model: root.wf ? root.wf.userPresets : []

            delegate: Rectangle {
                id: presetRow
                required property int index
                required property var modelData
                readonly property bool isCorrupt: Boolean(modelData.isCorrupt)
                readonly property bool isRenaming: root.renamingId.length > 0 && root.renamingId === modelData.id

                Layout.fillWidth: true
                implicitHeight: isRenaming ? 34 : 32
                radius: 4
                color: isCorrupt ? "#2d2122" : (rowHover.hovered ? "#32343a" : "#212124")
                border.width: 1
                border.color: isCorrupt ? "#7a4448" : "#36363b"

                HoverHandler { id: rowHover }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 4
                    spacing: 4

                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        visible: !presetRow.isRenaming

                        MouseArea {
                            anchors.fill: parent
                            enabled: !presetRow.isCorrupt && root.controller.hasPhoto
                            cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                            onClicked: root.wf.applyPresetToCurrent(presetRow.modelData.id)
                        }

                        RowLayout {
                            anchors.fill: parent
                            spacing: 6
                            Text {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 0
                                text: presetRow.modelData.displayName || presetRow.modelData.name || ""
                                color: presetRow.isCorrupt ? "#ffb09b" : "#eeeef2"
                                font.pixelSize: 11
                                font.weight: Font.Medium
                                elide: Text.ElideRight
                                verticalAlignment: Text.AlignVCenter
                            }
                            Text {
                                visible: !presetRow.isCorrupt && (presetRow.modelData.fieldCount || 0) > 0
                                text: (presetRow.modelData.fieldCount || 0).toString()
                                color: "#848490"
                                font.family: "monospace"
                                font.pixelSize: 9
                                verticalAlignment: Text.AlignVCenter
                            }
                        }
                    }

                    TextField {
                        objectName: "renamePresetField_" + presetRow.index
                        visible: presetRow.isRenaming
                        Layout.fillWidth: true
                        Layout.preferredHeight: 24
                        text: root.renamingText
                        color: "#eeeef2"
                        font.pixelSize: 11
                        Component.onCompleted: if (visible) { forceActiveFocus(); selectAll() }
                        onVisibleChanged: if (visible) { forceActiveFocus(); selectAll() }
                        onTextEdited: root.renamingText = text
                        Keys.onEscapePressed: function(event) {
                            root.renamingId = ""
                            root.renamingText = ""
                            root.focusFinished()
                            event.accepted = true
                        }
                        onAccepted: {
                            if (root.wf.renamePreset(presetRow.modelData.id, root.renamingText)) {
                                root.renamingId = ""
                                root.renamingText = ""
                                root.focusFinished()
                            }
                        }
                        background: Rectangle {
                            radius: 3
                            color: "#181a1f"
                            border.width: 1
                            border.color: "#f2ce48"
                        }
                    }

                    ToolbarIconButton {
                        visible: presetRow.isRenaming
                        implicitWidth: 22
                        implicitHeight: 22
                        iconKind: "Check"
                        iconSize: 12
                        tooltipText: root.controller.trKey("确定")
                        onClicked: {
                            if (root.wf.renamePreset(presetRow.modelData.id, root.renamingText)) {
                                root.renamingId = ""
                                root.renamingText = ""
                                root.focusFinished()
                            }
                        }
                    }

                    ToolbarIconButton {
                        visible: !presetRow.isRenaming && !presetRow.isCorrupt
                        implicitWidth: 22
                        implicitHeight: 22
                        iconKind: "Pencil"
                        iconSize: 12
                        tooltipText: root.controller.trKey("重命名预设")
                        onClicked: {
                            root.renamingId = presetRow.modelData.id
                            root.renamingText = presetRow.modelData.name || ""
                        }
                    }

                    ToolbarIconButton {
                        objectName: "deletePresetButton_" + presetRow.index
                        visible: !presetRow.isRenaming
                        implicitWidth: 22
                        implicitHeight: 22
                        iconKind: "Trash"
                        iconSize: 12
                        tooltipText: root.controller.trKey("删除预设")
                        onClicked: root.wf.deletePreset(presetRow.modelData.id, presetRow.isCorrupt)
                    }
                }
            }
        }

        Text {
            visible: root.wf && root.wf.presetStatusMessage.length > 0
            Layout.fillWidth: true
            text: root.wf ? root.wf.presetStatusMessage : ""
            color: "#b1b1bc"
            font.pixelSize: 10
            elide: Text.ElideRight
            leftPadding: 2
        }
    }
}
