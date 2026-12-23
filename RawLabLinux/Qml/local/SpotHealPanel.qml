import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

ColumnLayout {
    id: root
    objectName: "spotHealPanel"
    required property var controller
    readonly property var lt: controller ? controller.localTools : null
    readonly property int selIdx: lt ? lt.selectedSpotIndex : -1
    readonly property var selSpot: lt ? lt.selectedSpot : ({})

    spacing: 10

    // Tool settings card
    Rectangle {
        Layout.fillWidth: true
        implicitHeight: toolCol.implicitHeight + 20
        radius: 6
        color: "#22242a"
        border.width: 1
        border.color: "#383a42"

        ColumnLayout {
            id: toolCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 10
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                EditorIcon {
                    kind: "SpotHeal"
                    Layout.preferredWidth: 15
                    Layout.preferredHeight: 15
                    color: root.lt && root.lt.spotHealModified ? "#f2ce48" : "#c6c6d0"
                }

                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.controller.trKey("污点修复")
                    color: "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }

                Button {
                    objectName: "clearAllSpotsButton"
                    visible: root.lt && root.lt.spotHealModified
                    enabled: root.controller.hasPhoto
                    implicitHeight: 22
                    leftPadding: 6; rightPadding: 6
                    focusPolicy: Qt.NoFocus
                    onClicked: root.lt.clearAllSpotHeal()
                    contentItem: Text {
                        text: root.controller.trKey("清空")
                        color: "#d4d4de"
                        font.pixelSize: 10
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.hovered ? "#3a3d46" : "#2c2e36"
                        border.width: 1
                        border.color: "#444750"
                    }
                }
            }

            // Heal vs Clone segmented pills
            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                Button {
                    objectName: "spotModeHealButton"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    implicitHeight: 25
                    focusPolicy: Qt.NoFocus
                    readonly property bool selected: root.lt && root.lt.spotMode === 0
                    onClicked: root.lt.setSpotMode(0)
                    contentItem: Text {
                        text: root.controller.trKey("修复")
                        color: parent.selected ? "#252110" : "#d8d8e2"
                        font.pixelSize: 11
                        font.weight: parent.selected ? Font.DemiBold : Font.Normal
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.selected ? "#f2ce48" : "#1c1e24"
                        border.width: 1
                        border.color: parent.selected ? "#f2ce48" : "#3c3e47"
                    }
                }

                Button {
                    objectName: "spotModeCloneButton"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    implicitHeight: 25
                    focusPolicy: Qt.NoFocus
                    readonly property bool selected: root.lt && root.lt.spotMode === 1
                    onClicked: root.lt.setSpotMode(1)
                    contentItem: Text {
                        text: root.controller.trKey("仿制")
                        color: parent.selected ? "#252110" : "#d8d8e2"
                        font.pixelSize: 11
                        font.weight: parent.selected ? Font.DemiBold : Font.Normal
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.selected ? "#f2ce48" : "#1c1e24"
                        border.width: 1
                        border.color: parent.selected ? "#f2ce48" : "#3c3e47"
                    }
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
                color: "#888894"
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }
        }
    }

    // Empty hint
    Rectangle {
        visible: !root.lt || root.lt.spotCount === 0
        Layout.fillWidth: true
        implicitHeight: emptySpotLabel.implicitHeight + 20
        radius: 6
        color: "#1f2126"
        border.width: 1
        border.color: "#32343c"

        Text {
            id: emptySpotLabel
            anchors.fill: parent
            anchors.margins: 10
            text: root.controller.trKey("尚无污点修复条目。直接在照片上点击或拖动即可修复。")
            color: "#9898a6"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
    }

    // Spot list + selected spot inspector
    Rectangle {
        visible: root.lt && root.lt.spotCount > 0
        Layout.fillWidth: true
        implicitHeight: listCol.implicitHeight + 20
        radius: 6
        color: "#22242a"
        border.width: 1
        border.color: "#383a42"

        ColumnLayout {
            id: listCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 10
            spacing: 8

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
                    radius: 4
                    color: selected ? "#2e323c" : "#1b1d22"
                    border.width: 1
                    border.color: selected ? "#f2ce48" : "#34363f"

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
                            color: spotRow.selected ? "#f2ce48" : "#eeeef2"
                            font.pixelSize: 11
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
                color: "#333640"
            }

            // Selected spot item controls
            ColumnLayout {
                visible: root.selIdx >= 0
                Layout.fillWidth: true
                spacing: 6

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 4

                    Button {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        implicitHeight: 23
                        focusPolicy: Qt.NoFocus
                        readonly property bool selected: root.selSpot.mode === 0
                        onClicked: root.lt.setSpotItemMode(root.selIdx, 0)
                        contentItem: Text { text: root.controller.trKey("修复"); color: parent.selected ? "#252110" : "#d8d8e2"; font.pixelSize: 10; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                        background: Rectangle { radius: 3; color: parent.selected ? "#f2ce48" : "#1c1e24"; border.width: 1; border.color: parent.selected ? "#f2ce48" : "#3c3e47" }
                    }
                    Button {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        implicitHeight: 23
                        focusPolicy: Qt.NoFocus
                        readonly property bool selected: root.selSpot.mode === 1
                        onClicked: root.lt.setSpotItemMode(root.selIdx, 1)
                        contentItem: Text { text: root.controller.trKey("仿制"); color: parent.selected ? "#252110" : "#d8d8e2"; font.pixelSize: 10; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                        background: Rectangle { radius: 3; color: parent.selected ? "#f2ce48" : "#1c1e24"; border.width: 1; border.color: parent.selected ? "#f2ce48" : "#3c3e47" }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 4

                    Button {
                        objectName: "spotSourceAutoButton"
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        implicitHeight: 23
                        focusPolicy: Qt.NoFocus
                        readonly property bool selected: root.selSpot.sourceMode === 0
                        onClicked: root.lt.setSpotItemSourceMode(root.selIdx, 0)
                        contentItem: Text { text: root.controller.trKey("自动采样源"); color: parent.selected ? "#252110" : "#d8d8e2"; font.pixelSize: 10; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight }
                        background: Rectangle { radius: 3; color: parent.selected ? "#f2ce48" : "#1c1e24"; border.width: 1; border.color: parent.selected ? "#f2ce48" : "#3c3e47" }
                    }
                    Button {
                        objectName: "spotSourceManualButton"
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        implicitHeight: 23
                        focusPolicy: Qt.NoFocus
                        readonly property bool selected: root.selSpot.sourceMode === 1
                        onClicked: root.lt.setSpotItemSourceMode(root.selIdx, 1)
                        contentItem: Text { text: root.controller.trKey("手动采样源"); color: parent.selected ? "#252110" : "#d8d8e2"; font.pixelSize: 10; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight }
                        background: Rectangle { radius: 3; color: parent.selected ? "#f2ce48" : "#1c1e24"; border.width: 1; border.color: parent.selected ? "#f2ce48" : "#3c3e47" }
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
}
