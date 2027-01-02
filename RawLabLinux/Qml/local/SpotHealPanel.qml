import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 无外框污点修复控制区（承载在 InspectorDock 的“局部 -> 污点修复”可折叠分区内）。
ColumnLayout {
    id: root
    objectName: "spotHealPanel"
    required property var controller
    readonly property var lt: controller ? controller.localTools : null
    readonly property int selIdx: lt ? lt.selectedSpotIndex : -1
    readonly property var selSpot: lt ? lt.selectedSpot : ({})

    spacing: 8

    // Heal vs Clone segmented pills + Clear
    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        FlatButton {
            objectName: "spotModeHealButton"
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            compact: true
            selected: root.lt && root.lt.spotMode === 0
            text: root.controller.trKey("修复")
            onClicked: root.lt.setSpotMode(0)
        }

        FlatButton {
            objectName: "spotModeCloneButton"
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            compact: true
            selected: root.lt && root.lt.spotMode === 1
            text: root.controller.trKey("仿制")
            onClicked: root.lt.setSpotMode(1)
        }

        FlatButton {
            objectName: "clearAllSpotsButton"
            visible: root.lt && root.lt.spotHealModified
            enabled: root.controller.hasPhoto
            compact: true
            text: root.controller.trKey("清空")
            onClicked: root.lt.clearAllSpotHeal()
        }
    }

    ParameterRow {
        Layout.fillWidth: true
        label: root.controller.trKey("半径")
        value: root.lt ? root.lt.spotRadius * 100.0 : 1.8
        from: 0.1; to: 25.0; stepSize: 0.1; defaultValue: 1.8; decimals: 1; unit: "%"
        onValueEdited: function(v, _i) { root.lt.setSpotRadius(v / 100.0) }
    }

    ParameterRow {
        Layout.fillWidth: true
        label: root.controller.trKey("羽化")
        value: root.lt ? root.lt.spotFeather : 50.0
        from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 50.0; decimals: 0; unit: "%"
        onValueEdited: function(v, _i) { root.lt.setSpotFeather(v) }
    }

    ParameterRow {
        Layout.fillWidth: true
        label: root.controller.trKey("不透明度")
        value: root.lt ? root.lt.spotOpacity : 100.0
        from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 100.0; decimals: 0; unit: "%"
        onValueEdited: function(v, _i) { root.lt.setSpotOpacity(v) }
    }

    Text {
        Layout.fillWidth: true
        text: root.controller.trKey("点击创建圆点修复 · 拖动绘制路径 · Alt+点击指定采样源")
        color: Theme.subtle
        font.pixelSize: Theme.captionSize
        wrapMode: Text.WordWrap
    }

    Text {
        visible: !root.lt || root.lt.spotCount === 0
        Layout.fillWidth: true
        text: root.controller.trKey("尚无污点修复条目。直接在照片上点击或拖动即可修复。")
        color: Theme.muted
        font.pixelSize: Theme.captionSize
        wrapMode: Text.WordWrap
    }

    // Spot list + selected spot inspector
    ColumnLayout {
        visible: root.lt && root.lt.spotCount > 0
        Layout.fillWidth: true
        spacing: 8

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.divider }

        Repeater {
            model: root.lt ? root.lt.spotItems : []
            delegate: Rectangle {
                id: spotRow
                required property var modelData
                required property int index
                objectName: "spotItemRow_" + index
                readonly property bool selected: root.selIdx === index
                Layout.fillWidth: true
                implicitHeight: 32
                radius: Theme.radiusControl
                color: selected ? Theme.selectedSurface : Theme.raisedSurface

                MouseArea {
                    anchors.fill: parent
                    onClicked: root.lt.setSelectedSpotIndex(spotRow.index)
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 4
                    spacing: 5

                    DarkSwitch {
                        checkedState: spotRow.modelData.enabled
                        onToggled: root.lt.setSpotItemEnabled(spotRow.index, checked)
                    }

                    Text {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        text: "#" + (spotRow.index + 1) + " · " +
                              root.controller.trKey(spotRow.modelData.mode === 1 ? "仿制" : "修复") + " · " +
                              root.controller.trKey(spotRow.modelData.shape === 1 ? "路径" : "圆点")
                        color: spotRow.selected ? Theme.accent : Theme.foreground
                        font.pixelSize: Theme.captionSize
                        elide: Text.ElideRight
                    }

                    ToolbarIconButton {
                        objectName: "deleteSpotButton_" + spotRow.index
                        implicitWidth: 22
                        implicitHeight: 22
                        iconKind: "Trash"
                        iconSize: 12
                        tooltipText: root.controller.trKey("删除")
                        onClicked: root.lt.removeSpotItem(spotRow.index)
                    }
                }
            }
        }

        Rectangle {
            visible: root.selIdx >= 0
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.divider
        }

        ColumnLayout {
            visible: root.selIdx >= 0
            Layout.fillWidth: true
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                FlatButton {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    compact: true
                    selected: root.selSpot.mode === 0
                    text: root.controller.trKey("修复")
                    onClicked: root.lt.setSpotItemMode(root.selIdx, 0)
                }
                FlatButton {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    compact: true
                    selected: root.selSpot.mode === 1
                    text: root.controller.trKey("仿制")
                    onClicked: root.lt.setSpotItemMode(root.selIdx, 1)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                FlatButton {
                    objectName: "spotSourceAutoButton"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    compact: true
                    selected: root.selSpot.sourceMode === 0
                    text: root.controller.trKey("自动采样源")
                    onClicked: root.lt.setSpotItemSourceMode(root.selIdx, 0)
                }
                FlatButton {
                    objectName: "spotSourceManualButton"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    compact: true
                    selected: root.selSpot.sourceMode === 1
                    text: root.controller.trKey("手动采样源")
                    onClicked: root.lt.setSpotItemSourceMode(root.selIdx, 1)
                }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("半径")
                value: (root.selSpot.radius !== undefined ? root.selSpot.radius : 0.018) * 100.0
                from: 0.1; to: 25.0; stepSize: 0.1; defaultValue: 1.8; decimals: 1; unit: "%"
                onValueEdited: function(v, i) { root.lt.setSpotItemRadius(root.selIdx, v / 100.0, i) }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("羽化")
                value: root.selSpot.feather !== undefined ? root.selSpot.feather : 50.0
                from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 50.0; decimals: 0; unit: "%"
                onValueEdited: function(v, i) { root.lt.setSpotItemFeather(root.selIdx, v, i) }
            }

            ParameterRow {
                Layout.fillWidth: true
                label: root.controller.trKey("不透明度")
                value: root.selSpot.opacity !== undefined ? root.selSpot.opacity : 100.0
                from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 100.0; decimals: 0; unit: "%"
                onValueEdited: function(v, i) { root.lt.setSpotItemOpacity(root.selIdx, v, i) }
            }
        }
    }
}
