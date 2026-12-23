import QtQuick
import RawLabLinux

Item {
    id: root
    objectName: "focusPointOverlay"

    required property var controller
    required property rect imageBounds
    readonly property var loupe: controller ? controller.loupe : null

    readonly property bool showReticle: loupe !== null && loupe.focusPointAvailable &&
                                        loupe.focusPointVisible &&
                                        imageBounds.width > 4 && imageBounds.height > 4
    readonly property real centerX: imageBounds.x + (loupe ? loupe.focusNormX : 0.5) * imageBounds.width
    readonly property real centerY: imageBounds.y + (loupe ? loupe.focusNormY : 0.5) * imageBounds.height
    readonly property real boxW: loupe && loupe.focusHasBox
        ? Math.max(26, loupe.focusNormWidth * imageBounds.width)
        : 36
    readonly property real boxH: loupe && loupe.focusHasBox
        ? Math.max(26, loupe.focusNormHeight * imageBounds.height)
        : 36

    // AF Reticle / Box
    Item {
        id: reticleBox
        objectName: "focusReticleBox"
        visible: root.showReticle
        x: Math.round(root.centerX - width * 0.5)
        y: Math.round(root.centerY - height * 0.5)
        width: Math.round(root.boxW)
        height: Math.round(root.boxH)

        // Subtle dark outer halo for contrast on highlights
        Rectangle {
            anchors.fill: parent
            anchors.margins: -1
            color: "transparent"
            border.width: 3
            border.color: "#88000000"
            radius: 2
        }

        // Crisp amber/red-accented AF box
        Rectangle {
            anchors.fill: parent
            color: "#18f2ce48"
            border.width: 1.5
            border.color: "#f2ce48"
            radius: 2
        }

        // Center crosshair ticks
        Rectangle {
            anchors.centerIn: parent
            width: 10
            height: 1.5
            color: "#f2ce48"
        }
        Rectangle {
            anchors.centerIn: parent
            width: 1.5
            height: 10
            color: "#f2ce48"
        }

        // Source label chip right below box
        Rectangle {
            visible: root.loupe && root.loupe.focusSourceLabel.length > 0
            anchors.top: parent.bottom
            anchors.topMargin: 5
            anchors.horizontalCenter: parent.horizontalCenter
            width: srcText.implicitWidth + 10
            height: 18
            radius: 3
            color: "#d923252a"
            border.width: 1
            border.color: "#99f2ce48"

            Text {
                id: srcText
                anchors.centerIn: parent
                text: root.loupe ? root.loupe.focusSourceLabel : ""
                color: "#f2ce48"
                font.family: "monospace"
                font.pixelSize: 10
            }
        }
    }

    // Non-blocking fallback status pill when AF metadata is absent, manual, raster, or outside crop
    Rectangle {
        objectName: "focusStatusPill"
        visible: !root.showReticle && root.loupe !== null && root.loupe.focusStatusMessage.length > 0
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        anchors.margins: 14
        width: Math.min(parent.width - 28, statusText.implicitWidth + 24)
        height: 28
        radius: 5
        color: "#d923252a"
        border.width: 1
        border.color: "#444449"

        Row {
            anchors.centerIn: parent
            spacing: 6

            EditorIcon {
                width: 13
                height: 13
                anchors.verticalCenter: parent.verticalCenter
                kind: "FocusPoint"
                color: "#b1b1bc"
            }

            Text {
                id: statusText
                text: root.loupe ? root.loupe.focusStatusMessage : ""
                color: "#b1b1bc"
                font.pixelSize: 11
                anchors.verticalCenter: parent.verticalCenter
            }
        }
    }
}
