import QtQuick

// 侧面板与画布之间 5 像素宽的拖动条。面板宽度由主窗口保存，这里只算出拖动后的新宽度。
Item {
    id: root

    required property real panelWidth
    property real minimumWidth: 0
    property real maximumWidth: 1000
    property bool panelOnLeft: true  // 面板在左时向右拖变宽，在右时相反
    signal resized(real width)

    implicitWidth: 5

    Rectangle {
        anchors.horizontalCenter: parent.horizontalCenter
        width: 1
        height: parent.height
        color: "#444449"
    }

    MouseArea {
        anchors.fill: parent
        cursorShape: Qt.SizeHorCursor
        property real startX: 0
        property real startWidth: 0
        // 拖动条会跟着面板移动，所以按窗口坐标算。
        onPressed: function(mouse) {
            startX = mapToItem(null, mouse.x, 0).x
            startWidth = root.panelWidth
        }
        onPositionChanged: function(mouse) {
            if (!pressed) return
            const moved = mapToItem(null, mouse.x, 0).x - startX
            root.resized(Math.max(root.minimumWidth, Math.min(root.maximumWidth, startWidth + (root.panelOnLeft ? moved : -moved))))
        }
    }
}
