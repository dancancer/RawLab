import QtQuick
import QtQuick.Controls
import RawLabLinux

Item {
    id: root
    objectName: "splitCompareOverlay"

    required property var controller
    required property rect imageBounds
    readonly property var loupe: controller ? controller.loupe : null

    readonly property real splitRatio: loupe ? loupe.splitPosition : 0.5
    readonly property real dividerX: imageBounds.x + imageBounds.width * splitRatio

    // Before pill (left)
    Rectangle {
        objectName: "splitBeforeBadge"
        visible: root.imageBounds.width > 120 && (root.dividerX - root.imageBounds.x) > 74
        x: root.imageBounds.x + 12
        y: root.imageBounds.y + 12
        width: beforeLabel.implicitWidth + 16
        height: 24
        radius: 4
        color: "#cc23252a"
        border.width: 1
        border.color: "#66eeeef2"

        Text {
            id: beforeLabel
            anchors.centerIn: parent
            text: root.controller.trKey("调整前")
            color: "#eeeef2"
            font.pixelSize: 11
            font.weight: Font.Medium
        }
    }

    // After pill (right)
    Rectangle {
        objectName: "splitAfterBadge"
        visible: root.imageBounds.width > 120 && ((root.imageBounds.x + root.imageBounds.width) - root.dividerX) > 74
        x: root.imageBounds.x + root.imageBounds.width - width - 12
        y: root.imageBounds.y + 12
        width: afterLabel.implicitWidth + 16
        height: 24
        radius: 4
        color: "#cc23252a"
        border.width: 1
        border.color: "#bbf2ce48"

        Text {
            id: afterLabel
            anchors.centerIn: parent
            text: root.controller.trKey("调整后")
            color: "#f2ce48"
            font.pixelSize: 11
            font.weight: Font.DemiBold
        }
    }

    // Crisp vertical divider line bounded to targetImageRect
    Rectangle {
        x: Math.round(root.dividerX) - 1
        y: root.imageBounds.y
        width: 3
        height: root.imageBounds.height
        color: "#66000000"

        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            width: 1
            height: parent.height
            color: dragArea.containsMouse || dragArea.pressed ? "#f2ce48" : "#e6eeeef2"
        }
    }

    // Center draggable circular handle
    Rectangle {
        id: handlePill
        x: Math.round(root.dividerX) - width / 2
        y: Math.round(root.imageBounds.y + root.imageBounds.height * 0.5) - height / 2
        width: 28
        height: 28
        radius: 14
        color: "#e023252a"
        border.width: 1.5
        border.color: dragArea.containsMouse || dragArea.pressed ? "#f2ce48" : "#d0eeeef2"

        Text {
            anchors.centerIn: parent
            text: "◀▶"
            color: dragArea.containsMouse || dragArea.pressed ? "#f2ce48" : "#eeeef2"
            font.pixelSize: 9
        }
    }

    // Narrow 24 px hit-strip along the divider so dragging outside still pans/zooms
    MouseArea {
        id: dragArea
        objectName: "splitDividerHandle"
        x: Math.round(root.dividerX) - 12
        y: root.imageBounds.y
        width: 24
        height: root.imageBounds.height
        hoverEnabled: true
        cursorShape: Qt.SplitHCursor
        acceptedButtons: Qt.LeftButton

        function updateFromLocalX(localX) {
            if (!root.loupe || root.imageBounds.width <= 4) return
            const parentX = x + localX
            const ratio = (parentX - root.imageBounds.x) / root.imageBounds.width
            root.loupe.setSplitPosition(Math.max(0.05, Math.min(0.95, ratio)))
        }

        onPositionChanged: function(mouse) {
            if (pressed) updateFromLocalX(mouse.x)
        }
        onDoubleClicked: {
            if (root.loupe) root.loupe.resetSplitPosition()
        }

        ToolTip.visible: containsMouse && !pressed
        ToolTip.delay: 500
        ToolTip.text: root.controller.trKey("双击重置居中")
    }
}
