import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

CollapsibleSection {
    id: root
    objectName: "userPresetsSection"

    required property var controller
    readonly property var wf: root.controller ? root.controller.workflow : null
    property string renamingId: ""
    property string renamingText: ""

    signal savePresetRequested()
    signal focusFinished()

    title: root.controller.trKey("用户预设")
    expanded: true
    contentSpacing: 6

    headerTrailing: FlatButton {
        objectName: "saveUserPresetButton"
        compact: true
        implicitHeight: 24
        leftPadding: 8
        rightPadding: 8
        enabled: root.controller.hasPhoto
        text: "+ " + root.controller.trKey("保存预设")
        onClicked: root.savePresetRequested()
    }

    Text {
        visible: !root.wf || root.wf.presetCount === 0
        Layout.fillWidth: true
        text: root.controller.trKey("暂无用户预设")
        color: Theme.subtle
        font.pixelSize: Theme.captionSize
        leftPadding: 2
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
            radius: Theme.radiusControl
            color: isCorrupt ? Theme.dangerBg : (rowHover.hovered ? Theme.hoverSurface : Theme.raisedSurface)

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
                            color: presetRow.isCorrupt ? Theme.danger : Theme.foreground
                            font.pixelSize: Theme.bodySize
                            elide: Text.ElideRight
                            verticalAlignment: Text.AlignVCenter
                        }
                        Text {
                            visible: !presetRow.isCorrupt && (presetRow.modelData.fieldCount || 0) > 0
                            text: (presetRow.modelData.fieldCount || 0).toString()
                            color: Theme.subtle
                            font.family: "monospace"
                            font.pixelSize: Theme.smallSize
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
                    color: Theme.foreground
                    font.pixelSize: Theme.captionSize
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
                        radius: Theme.radiusSmall
                        color: Theme.inputSurface
                        border.width: 1
                        border.color: Theme.accent
                    }
                }

                ToolbarIconButton {
                    visible: presetRow.isRenaming
                    implicitWidth: 24
                    implicitHeight: 24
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
                    implicitWidth: 24
                    implicitHeight: 24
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
                    implicitWidth: 24
                    implicitHeight: 24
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
        color: Theme.muted
        font.pixelSize: Theme.captionSize
        elide: Text.ElideRight
        leftPadding: 2
    }
}
