import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import RawLabLinux

Window {
    id: root
    width: 1280
    height: 800
    minimumWidth: 950
    minimumHeight: 620
    visible: true
    title: developController.hasPhoto ? ("RawLab — " + developController.fileName) : "RawLab"
    color: "#1c1c1e"

    property alias controller: developController
    property alias viewport: rawViewport

    DevelopController {
        id: developController
    }

    FileDialog {
        id: openDialog
        title: developController.trKey("打开照片")
        nameFilters: [
            "Photos (*.arw *.dng *.cr3 *.cr2 *.nef *.raf *.orf *.rw2 *.pef *.x3f *.jpg *.jpeg *.png *.tif *.tiff)",
            "All Files (*)"
        ]
        onAccepted: developController.openUrl(selectedFile)
    }

    Shortcut {
        sequence: "Ctrl+O"
        onActivated: openDialog.open()
    }

    Shortcut {
        sequence: "Ctrl+0"
        onActivated: {
            if (!developController.fitMode) {
                developController.toggleFitActual()
            }
        }
    }

    Shortcut {
        sequence: "Ctrl+1"
        onActivated: {
            if (developController.hasPhoto) {
                developController.setActualSize()
            }
        }
    }

    component ChromeButton: Button {
        id: btn
        property bool active: false
        implicitHeight: 28
        leftPadding: 10
        rightPadding: 10
        focusPolicy: Qt.NoFocus
        font.pixelSize: 12
        contentItem: Text {
            text: btn.text
            font: btn.font
            color: btn.active ? "#252110" : (btn.enabled ? "#eeeef2" : "#787882")
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 5
            color: btn.active
                   ? "#f2ce48"
                   : (btn.down ? "#3c3c40" : (btn.hovered ? "#38383c" : "#303033"))
            border.width: 1
            border.color: btn.active ? "#f2ce48" : "#444449"
        }
    }

    Item {
        id: keyScope
        anchors.fill: parent
        focus: true

        Keys.onPressed: function(event) {
            if (event.key === Qt.Key_Backslash && !event.isAutoRepeat) {
                developController.setComparingBefore(true)
                event.accepted = true
            }
        }
        Keys.onReleased: function(event) {
            if (event.key === Qt.Key_Backslash && !event.isAutoRepeat) {
                developController.setComparingBefore(false)
                event.accepted = true
            }
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // 44 px top toolbar (#272729 + 1 px bottom hairline #444449)
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 44
                color: "#272729"

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    spacing: 8

                    ChromeButton {
                        text: developController.trKey("打开照片") + "…"
                        onClicked: openDialog.open()
                    }

                    Text {
                        Layout.fillWidth: true
                        text: developController.hasPhoto ? developController.fileName : developController.trKey("未选择")
                        color: developController.hasPhoto ? "#eeeef2" : "#b9b9c3"
                        font.pixelSize: 13
                        elide: Text.ElideMiddle
                        verticalAlignment: Text.AlignVCenter
                    }

                    ChromeButton {
                        text: developController.trKey("对比") + " (\\)"
                        enabled: developController.hasPhoto
                        active: developController.comparingBefore
                        onClicked: developController.setComparingBefore(!developController.comparingBefore)
                    }

                    ChromeButton {
                        text: developController.fitMode ? developController.trKey("适合窗口") : developController.trKey("1:1")
                        enabled: developController.hasPhoto
                        active: !developController.fitMode
                        onClicked: developController.toggleFitActual()
                    }

                    ChromeButton {
                        text: developController.trKey("照片四周留白")
                        active: developController.canvasMargin > 0
                        onClicked: developController.setCanvasMargin(developController.canvasMargin > 0 ? 0 : 16)
                    }
                }

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    color: "#444449"
                }
            }

            // Central dark photo canvas (#1c1c1e)
            Rectangle {
                id: canvasArea
                Layout.fillWidth: true
                Layout.fillHeight: true
                color: "#1c1c1e"
                clip: true

                RawViewportItem {
                    id: rawViewport
                    anchors.fill: parent
                    Component.onCompleted: developController.attachViewport(rawViewport)
                }

                MouseArea {
                    id: panArea
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton
                    property real lastX: 0
                    property real lastY: 0

                    onPressed: function(mouse) {
                        keyScope.forceActiveFocus()
                        lastX = mouse.x
                        lastY = mouse.y
                    }
                    onPositionChanged: function(mouse) {
                        if (pressed && !developController.fitMode) {
                            developController.panBy(mouse.x - lastX, mouse.y - lastY)
                            lastX = mouse.x
                            lastY = mouse.y
                        }
                    }
                    onDoubleClicked: {
                        if (developController.hasPhoto) {
                            developController.toggleFitActual()
                        }
                    }
                }

                WheelHandler {
                    acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                    onWheel: function(event) {
                        if (!developController.hasPhoto || event.angleDelta.y === 0) {
                            return
                        }
                        const factor = event.angleDelta.y > 0 ? 1.12 : (1.0 / 1.12)
                        const base = developController.fitMode
                                     ? (rawViewport.effectiveFitScale > 0 ? rawViewport.effectiveFitScale : 1.0)
                                     : developController.zoomScale
                        developController.setZoomScale(base * factor)
                    }
                }

                DropArea {
                    id: fileDropArea
                    anchors.fill: parent
                    keys: ["text/uri-list"]
                    onDropped: function(drop) {
                        if (drop.hasUrls && drop.urls.length > 0) {
                            developController.openUrl(drop.urls[0])
                        }
                    }
                }

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 2
                    color: "transparent"
                    border.width: fileDropArea.containsDrag ? 1 : 0
                    border.color: "#f2ce48"
                }

                Text {
                    anchors.centerIn: parent
                    visible: !developController.hasPhoto && developController.errorMessage.length === 0
                    text: developController.trKey("打开 RAW 照片") + " (Ctrl+O)"
                    color: "#b9b9c3"
                    font.pixelSize: 13
                }

                // CanvasErrorBanner (#ffb09b soft error)
                Rectangle {
                    id: errorBanner
                    visible: developController.errorMessage.length > 0
                    anchors.top: parent.top
                    anchors.topMargin: 16
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.min(parent.width - 32, errorText.implicitWidth + 28)
                    height: errorText.implicitHeight + 16
                    radius: 8
                    color: "#24272d"
                    border.width: 1
                    border.color: "#ffb09b"

                    Text {
                        id: errorText
                        anchors.centerIn: parent
                        width: Math.min(implicitWidth, canvasArea.width - 60)
                        text: developController.errorMessage
                        color: "#ffb09b"
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                    }
                }
            }

            // 28 px bottom status bar (#212124 + 1 px top hairline #444449)
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                color: "#212124"

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    height: 1
                    color: "#444449"
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    spacing: 16

                    Text {
                        text: (developController.imageWidth > 0 && developController.imageHeight > 0)
                              ? (developController.imageWidth + " × " + developController.imageHeight)
                              : "—"
                        color: "#b9b9c3"
                        font.family: "monospace"
                        font.pixelSize: 11
                    }

                    Text {
                        text: developController.backendName
                        color: "#b9b9c3"
                        font.family: "monospace"
                        font.pixelSize: 11
                    }

                    Text {
                        text: developController.fitMode
                              ? developController.trKey("适合窗口")
                              : (Math.round(developController.zoomScale * 100) + "%")
                        color: "#b9b9c3"
                        font.family: "monospace"
                        font.pixelSize: 11
                    }

                    Item {
                        Layout.fillWidth: true
                    }

                    RowLayout {
                        visible: developController.busy
                        spacing: 6

                        Rectangle {
                            width: 6
                            height: 6
                            radius: 3
                            color: "#f2ce48"
                        }

                        Text {
                            text: developController.trKey("正在显影…")
                            color: "#f2ce48"
                            font.family: "monospace"
                            font.pixelSize: 11
                        }
                    }
                }
            }
        }
    }
}
