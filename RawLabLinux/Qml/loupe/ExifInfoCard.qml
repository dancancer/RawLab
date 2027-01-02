import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "photoInfoOverlay"

    required property var controller
    readonly property var loupe: controller ? controller.loupe : null

    signal closeRequested()

    width: Math.min(352, parent ? parent.width - 28 : 352)
    height: infoCol.implicitHeight + 22
    radius: Theme.radiusPopup
    color: Theme.overlaySurface
    border.width: 1
    border.color: Theme.outline

    function exposureLine() {
        if (!loupe) return ""
        const parts = []
        if (loupe.focalLengthText.length > 0) parts.push(loupe.focalLengthText)
        if (loupe.apertureText.length > 0) parts.push(loupe.apertureText)
        if (loupe.shutterText.length > 0) parts.push(loupe.shutterText)
        if (loupe.isoText.length > 0) parts.push(loupe.isoText)
        if (loupe.exposureBiasText.length > 0) parts.push(loupe.exposureBiasText)
        return parts.join(" · ")
    }

    component InfoLine: RowLayout {
        property string label: ""
        property string value: ""
        property bool mono: false
        Layout.fillWidth: true
        visible: value.length > 0
        spacing: 8

        Text {
            text: label
            color: Theme.muted
            font.pixelSize: Theme.captionSize
            Layout.preferredWidth: 68
            elide: Text.ElideRight
        }
        Text {
            Layout.fillWidth: true
            text: value
            color: Theme.foreground
            font.family: mono ? "monospace" : ""
            font.pixelSize: Theme.captionSize
            elide: Text.ElideRight
        }
    }

    ColumnLayout {
        id: infoCol
        anchors.fill: parent
        anchors.margins: 11
        spacing: 5

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Text {
                Layout.fillWidth: true
                text: root.controller.fileName
                color: "#eeeef2"
                font.pixelSize: 13
                font.weight: Font.DemiBold
                elide: Text.ElideMiddle
            }

            Rectangle {
                visible: root.loupe && root.loupe.fileFormatBadge.length > 0
                implicitWidth: fmtText.implicitWidth + 10
                implicitHeight: 18
                radius: 3
                color: "#21f2ce48"
                border.width: 1
                border.color: "#88f2ce48"
                Text {
                    id: fmtText
                    anchors.centerIn: parent
                    text: root.loupe ? root.loupe.fileFormatBadge : ""
                    color: "#f2ce48"
                    font.family: "monospace"
                    font.pixelSize: 10
                    font.weight: Font.DemiBold
                }
            }

            Button {
                implicitWidth: 20
                implicitHeight: 20
                padding: 0
                focusPolicy: Qt.NoFocus
                onClicked: root.closeRequested()
                contentItem: EditorIcon {
                    anchors.centerIn: parent
                    width: 12
                    height: 12
                    kind: "Dismiss"
                    color: "#b1b1bc"
                }
                background: Rectangle {
                    radius: 3
                    color: parent.hovered ? "#41454d" : "transparent"
                }
            }
        }

        Text {
            Layout.fillWidth: true
            text: root.controller.currentPath
            color: "#9a9aa6"
            font.family: "monospace"
            font.pixelSize: 10
            elide: Text.ElideMiddle
        }

        // Prominent EXIF exposure triangle strip
        Rectangle {
            objectName: "exifExposureStrip"
            Layout.fillWidth: true
            visible: root.exposureLine().length > 0
            implicitHeight: expText.implicitHeight + 10
            radius: 4
            color: "#212124"
            border.width: 1
            border.color: "#393a40"

            Text {
                id: expText
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                anchors.topMargin: 5
                anchors.bottomMargin: 5
                text: root.exposureLine()
                color: "#f2ce48"
                font.family: "monospace"
                font.pixelSize: 11
                font.weight: Font.Medium
                wrapMode: Text.WordWrap
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#3b3c42" }

        InfoLine {
            label: root.controller.trKey("相机")
            value: root.loupe ? root.loupe.cameraText : ""
        }
        InfoLine {
            label: root.controller.trKey("镜头")
            value: root.loupe ? root.loupe.lensText : ""
        }
        InfoLine {
            label: root.controller.trKey("分辨率")
            mono: true
            value: {
                const dim = root.loupe ? root.loupe.dimensionsMpText : ""
                const sz = root.loupe ? root.loupe.fileSizeText : ""
                if (dim.length > 0 && sz.length > 0) return dim + " · " + sz
                if (dim.length > 0) return dim
                return (root.controller.imageWidth > 0 && root.controller.imageHeight > 0)
                    ? (root.controller.imageWidth + " × " + root.controller.imageHeight)
                    : ""
            }
        }
        InfoLine {
            label: root.controller.trKey("拍摄时间")
            mono: true
            value: root.loupe ? root.loupe.captureDateText : ""
        }
        InfoLine {
            label: root.controller.trKey("显示色彩管理")
            mono: true
            value: (root.loupe ? root.loupe.statusBarColorLabel : "sRGB") + " · " + root.controller.backendName
        }

        RowLayout {
            Layout.fillWidth: true
            visible: root.loupe && root.loupe.clippingWarningsEnabled
            spacing: 12

            Text {
                text: root.controller.trKey("阴影溢出") + ": " + (root.loupe ? root.loupe.shadowClipPctText : "0.0%")
                color: "#4ea8ff"
                font.family: "monospace"
                font.pixelSize: 10
            }
            Text {
                text: root.controller.trKey("高光溢出") + ": " + (root.loupe ? root.loupe.highlightClipPctText : "0.0%")
                color: "#ff5c5c"
                font.family: "monospace"
                font.pixelSize: 10
            }
        }
    }
}
