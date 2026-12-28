import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 存储卡上的照片。单击只选一张，Ctrl 逐张加减，Shift 选一段，双击看大图；
// 键盘用方向键移动、空格选择、回车看大图、Ctrl+A 选中全部未导入的。
// 文件名和机型来自相机，不可信，这里和其他相机页面都按纯文本显示，不解析标签。
Item {
    id: root
    objectName: "cameraPhotoGrid"

    required property var link
    required property var strings
    readonly property var photos: link ? link.photos : null

    function takeFocus() { grid.forceActiveFocus() }
    function reportRows() {
        if (!link || grid.count === 0) return
        const columns = Math.max(1, Math.floor(grid.width / grid.cellWidth))
        const first = Math.floor(grid.contentY / grid.cellHeight) * columns
        const last = Math.ceil((grid.contentY + grid.height) / grid.cellHeight) * columns - 1
        // 往下多要一屏，继续滚动时不必等。
        link.showRows(first, last + (last - first + 1))
    }

    Timer { id: settle; interval: 120; onTriggered: root.reportRows() }

    GridView {
        id: grid
        objectName: "cameraPhotoGridView"
        anchors.fill: parent
        anchors.leftMargin: 14
        anchors.topMargin: 10
        clip: true
        model: root.photos
        cellWidth: Math.floor((width - 10) / Math.max(1, Math.floor((width - 10) / 184)))
        cellHeight: 176
        boundsBehavior: Flickable.StopAtBounds
        activeFocusOnTab: true
        keyNavigationEnabled: true
        currentIndex: 0
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        onContentYChanged: settle.restart()
        onWidthChanged: settle.restart()
        onHeightChanged: settle.restart()
        onCountChanged: {
            if (count > 0 && currentIndex < 0) currentIndex = 0  // 键盘总有一个起点
            settle.restart()
        }

        Keys.onPressed: function(event) {
            if (event.key === Qt.Key_Space) root.photos.toggle(currentIndex)
            else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) root.link.openPreview(currentIndex)
            else if (event.key === Qt.Key_A && event.modifiers === Qt.ControlModifier) root.photos.selectAllNew()
            else return
            event.accepted = true
        }

        delegate: Item {
            id: cell
            required property int index
            required property string name
            required property string kind
            required property string sizeText
            required property string timeText
            required property bool imported
            required property bool failed
            required property bool selected
            required property var image
            readonly property bool isCurrent: grid.activeFocus && GridView.isCurrentItem
            width: grid.cellWidth
            height: grid.cellHeight
            Accessible.role: Accessible.ListItem
            Accessible.name: name + (failed ? ", " + root.strings.trKey("导入失败") : imported ? ", " + root.strings.trKey("已导入") : "")
            Accessible.selected: selected

            Rectangle {
                objectName: "cameraPhotoCell"
                anchors.fill: parent
                anchors.margins: 5
                radius: 5
                color: cell.selected ? "#34332d" : (area.containsMouse ? "#2b2d33" : "#232326")
                border.width: cell.selected || cell.isCurrent ? 2 : 1
                border.color: cell.isCurrent ? "#7cb4f8" : (cell.selected ? "#f2ce48" : "#36363b")

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 8
                    spacing: 4

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        radius: 3
                        color: "#1c1c1e"
                        clip: true

                        CameraImageItem {
                            id: thumbnail
                            anchors.fill: parent
                            anchors.margins: 2
                            image: cell.image
                            opacity: cell.imported && !cell.selected ? 0.55 : 1.0
                        }
                        EditorIcon {
                            visible: !thumbnail.hasImage
                            anchors.centerIn: parent
                            width: 26
                            height: 26
                            kind: "Photo"
                            color: "#848490"
                        }
                        Rectangle {
                            visible: cell.selected
                            anchors.top: parent.top
                            anchors.left: parent.left
                            anchors.margins: 4
                            width: 18
                            height: 18
                            radius: 4
                            color: "#f2ce48"
                            EditorIcon { anchors.centerIn: parent; width: 11; height: 11; kind: "Check"; color: "#252110" }
                        }
                        Rectangle {
                            objectName: "cameraPhotoStateBadge"
                            visible: cell.imported || cell.failed
                            anchors.left: parent.left
                            anchors.bottom: parent.bottom
                            anchors.margins: 4
                            width: Math.min(stateText.implicitWidth + 10, parent.width - 8)
                            height: 18
                            radius: 3
                            color: cell.failed ? "#e6452020" : "#e61f3825"
                            Text {
                                id: stateText
                                anchors.centerIn: parent
                                width: parent.width - 10
                                text: cell.failed ? root.strings.trKey("导入失败") : root.strings.trKey("已导入")
                                color: cell.failed ? "#ffb09b" : "#7ee08f"
                                font.pixelSize: 10
                                elide: Text.ElideRight
                                horizontalAlignment: Text.AlignHCenter
                            }
                        }
                        Rectangle {
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.margins: 4
                            width: kindText.implicitWidth + 8
                            height: 16
                            radius: 3
                            color: "#cc23252a"
                            Text { id: kindText; anchors.centerIn: parent; text: cell.kind; color: "#b1b1bc"; font.family: "monospace"; font.pixelSize: 9 }
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        text: cell.name
                        textFormat: Text.PlainText
                        color: cell.selected ? "#f2ce48" : "#eeeef2"
                        font.pixelSize: 11
                        font.family: "monospace"
                        elide: Text.ElideMiddle
                    }
                    Text {
                        Layout.fillWidth: true
                        text: cell.timeText.length > 0 ? cell.timeText + " · " + cell.sizeText : cell.sizeText
                        color: "#9a9ca8"
                        font.pixelSize: 10
                        elide: Text.ElideRight
                    }
                }

                MouseArea {
                    id: area
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: function(mouse) {
                        grid.forceActiveFocus()
                        grid.currentIndex = cell.index
                        if (mouse.modifiers & Qt.ControlModifier) root.photos.toggle(cell.index)
                        else if (mouse.modifiers & Qt.ShiftModifier) root.photos.selectRange(cell.index)
                        else root.photos.select(cell.index)
                    }
                    onDoubleClicked: root.link.openPreview(cell.index)
                }
            }
        }
    }

    Column {
        objectName: "cameraCardEmpty"
        anchors.centerIn: parent
        width: Math.min(parent.width - 48, 640)
        spacing: 10
        visible: root.photos && root.photos.count === 0
        BusyIndicator {
            anchors.horizontalCenter: parent.horizontalCenter
            visible: root.link && root.link.phase === "listing"
            running: visible
            palette.dark: "#f2ce48"
        }
        Text {
            width: parent.width
            text: root.link && root.link.phase === "listing" ? root.strings.trKey("正在读取相机照片…")
                : (root.link && root.link.listed ? root.strings.trKey("相机中没有可导入的 RAW 或 JPEG 照片。") : (root.link ? root.link.listProblem : ""))
            color: "#b1b1bc"
            font.pixelSize: 13
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
        }
    }
}
