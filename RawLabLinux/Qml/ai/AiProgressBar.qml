import QtQuick

// progress 小于 0 表示总量未知，显示来回移动的短条。
Rectangle {
    id: root
    property real progress: -1
    readonly property bool indeterminate: progress < 0

    implicitHeight: 4
    radius: 2
    color: "#1b1d21"
    clip: true

    Rectangle {
        id: fill
        height: parent.height
        radius: 2
        color: "#f2ce48"
        width: root.indeterminate ? root.width * 0.3 : root.width * Math.min(1, root.progress)
        x: 0

        SequentialAnimation on x {
            running: root.indeterminate && root.visible
            loops: Animation.Infinite
            onRunningChanged: if (!running) fill.x = 0
            NumberAnimation { from: 0; to: root.width * 0.7; duration: 900; easing.type: Easing.InOutQuad }
            NumberAnimation { from: root.width * 0.7; to: 0; duration: 900; easing.type: Easing.InOutQuad }
        }
    }
}
