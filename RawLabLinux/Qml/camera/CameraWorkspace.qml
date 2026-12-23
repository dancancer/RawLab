import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 盖住整个主窗口的相机工作区。关闭它不会断开相机，照片仍会继续存下来。
Popup {
    id: root
    objectName: "cameraWorkspace"

    required property var controller       // CameraWorkspaceController
    required property var strings
    required property string dataDir
    property bool canOpenPhotos: true
    property bool wifiSelected: false
    property bool tetherSelected: false
    signal openPhotoRequested(string path)
    signal chooseFolderRequested()

    readonly property var link: controller ? (wifiSelected ? controller.wifi : controller.usb) : null
    readonly property bool connected: link && link.connected
    readonly property bool leaving: link && link.phase === "leaving"
    onLeavingChanged: { leavingDelay.elapsed = false; leavingDelay.running = leaving }
    readonly property bool showTether: connected && tetherSelected && (link.canPressShutter || link.canPreview)
    // 取景会让相机发热、占住反光镜，只在看得见的时候开着。只有 USB 相机有取景，
    // 切到 Wi-Fi 时 link 已经指向另一台，所以这里始终直接操作 USB 那一个。
    readonly property var usb: controller ? controller.usb : null
    readonly property bool wantsLiveView: opened && !wifiSelected && tetherSelected && usb !== null && usb.connected && usb.canPreview
    onWantsLiveViewChanged: if (usb && usb.connected) usb.setLiveView(wantsLiveView)
    // 导入结果说的是那份照片列表，换到别的页面就不再有意义。
    onTetherSelectedChanged: if (link) link.clearResult()
    onLinkChanged: if (opened && !connected) enterSource()

    function enterSource() {
        if (link && link.phase === "idle" && link.cameras.length === 0) link.findCameras()
    }
    function takeFocus() {
        if (showTether) tetherView.takeFocus()
        else if (connected) photoGrid.takeFocus()
        else connectPanel.focusPrimary()
    }

    x: 0
    y: 0
    width: parent ? parent.width : 0
    height: parent ? parent.height : 0
    padding: 0
    modal: true
    dim: false
    focus: true
    closePolicy: Popup.CloseOnEscape
    onOpened: { enterSource(); takeFocus() }
    onConnectedChanged: if (opened) Qt.callLater(takeFocus)
    onShowTetherChanged: if (opened) Qt.callLater(takeFocus)

    background: Rectangle { color: "#1c1c1e" }

    contentItem: Item {
        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 48
                color: "#303033"

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: 10
                    spacing: 12

                    EditorIcon { Layout.preferredWidth: 20; Layout.preferredHeight: 20; kind: "CameraCalibration"; color: "#f2ce48" }
                    Text { text: root.strings.trKey("相机"); color: "#eeeef2"; font.pixelSize: 15; font.weight: Font.DemiBold }

                    Row {
                        Layout.leftMargin: 8
                        spacing: 4
                        WorkspaceModeButton {
                            objectName: "cameraSourceUsb"
                            focusPolicy: Qt.TabFocus
                            iconKind: "CameraCalibration"
                            text: root.strings.trKey("USB 相机")
                            active: !root.wifiSelected
                            onClicked: root.wifiSelected = false
                        }
                        WorkspaceModeButton {
                            objectName: "cameraSourceWifi"
                            focusPolicy: Qt.TabFocus
                            iconKind: "Wifi"
                            text: "Sony Wi-Fi"
                            active: root.wifiSelected
                            onClicked: root.wifiSelected = true
                        }
                    }

                    Item { Layout.fillWidth: true }

                    Text { text: root.strings.trKey("保存到"); color: "#b1b1bc"; font.pixelSize: 12 }
                    Text {
                        objectName: "cameraImportFolderText"
                        // 路径最长，窗口窄时由它让位，右边的按钮必须完整。布局按整像素取宽，不进一就会平白省略。
                        Layout.fillWidth: true
                        Layout.minimumWidth: 60
                        Layout.maximumWidth: Math.min(340, Math.ceil(implicitWidth))
                        text: root.controller ? root.controller.importFolderText : ""
                        textFormat: Text.PlainText
                        color: "#eeeef2"
                        font.pixelSize: 12
                        font.family: "monospace"
                        elide: Text.ElideMiddle
                    }
                    CameraButton {
                        objectName: "cameraChooseFolderButton"
                        implicitHeight: 28
                        leftPadding: 10
                        rightPadding: 10
                        // 正在写的照片不会搬家，等这一批导完再换。
                        enabled: !root.link || root.link.phase !== "importing"
                        text: root.strings.trKey("更换保存位置") + "…"
                        onClicked: root.chooseFolderRequested()
                    }
                    ToolbarIconButton {
                        objectName: "cameraWorkspaceClose"
                        iconKind: "Dismiss"
                        iconSize: 16
                        focusPolicy: Qt.TabFocus
                        tooltipText: root.strings.trKey("关闭") + " (Esc)"
                        Accessible.name: root.strings.trKey("关闭")
                        onClicked: root.close()
                    }
                }
            }

            Rectangle {
                visible: root.connected
                Layout.fillWidth: true
                Layout.preferredHeight: 44
                color: "#26282d"

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: 14
                    spacing: 10

                    Rectangle { Layout.preferredWidth: 8; Layout.preferredHeight: 8; radius: 4; color: "#7ee08f" }
                    Text {
                        objectName: "cameraNameText"
                        // 同上，窗口窄时由机型名让位。
                        Layout.fillWidth: true
                        Layout.minimumWidth: 60
                        Layout.maximumWidth: Math.min(360, Math.ceil(implicitWidth))
                        text: root.link ? root.link.cameraName : ""
                        textFormat: Text.PlainText
                        color: "#eeeef2"
                        font.pixelSize: 13
                        font.weight: Font.Medium
                        elide: Text.ElideRight
                    }
                    Row {
                        visible: root.link && (root.link.canPressShutter || root.link.canPreview)
                        Layout.leftMargin: 10
                        spacing: 4
                        WorkspaceModeButton {
                            objectName: "cameraCardTab"
                            focusPolicy: Qt.TabFocus
                            iconKind: "ContactSheet"
                            text: root.strings.trKey("存储卡照片")
                            active: !root.tetherSelected
                            onClicked: root.tetherSelected = false
                        }
                        WorkspaceModeButton {
                            objectName: "cameraTetherTab"
                            focusPolicy: Qt.TabFocus
                            iconKind: "Exposure"
                            text: root.strings.trKey("联机拍摄")
                            active: root.tetherSelected
                            onClicked: root.tetherSelected = true
                        }
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        visible: !root.showTether && root.link && root.link.photos.count > 0
                        text: root.link ? root.link.countText("共 {0} 张", root.link.photos.count) : ""
                        color: "#9a9ca8"
                        font.pixelSize: 12
                    }
                    ToolbarIconButton {
                        objectName: "cameraRefreshButton"
                        visible: !root.showTether
                        enabled: root.link && root.link.phase === "ready"
                        iconKind: "Reset"
                        iconSize: 16
                        focusPolicy: Qt.TabFocus
                        tooltipText: root.strings.trKey("刷新照片列表")
                        Accessible.name: tooltipText
                        onClicked: root.link.refreshPhotos()
                    }
                    // 断开前要等最后一张照片，最长十几秒；一眨眼就完成的不显示。
                    Timer { id: leavingDelay; property bool elapsed: false; interval: 300; onTriggered: elapsed = true }
                    BusyIndicator {
                        visible: root.leaving && leavingDelay.elapsed
                        running: visible
                        implicitWidth: 20
                        implicitHeight: 20
                        padding: 0
                        palette.dark: "#f2ce48"
                    }
                    Text {
                        objectName: "cameraLeavingText"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 60
                        Layout.maximumWidth: Math.ceil(implicitWidth)
                        elide: Text.ElideRight
                        visible: root.leaving && leavingDelay.elapsed
                        text: root.link && root.link.capturing ? root.strings.trKey("正在保存最后一张照片并断开相机…") : root.strings.trKey("正在断开相机…")
                        color: "#f2ce48"
                        font.pixelSize: 12
                    }
                    CameraButton {
                        objectName: "cameraDisconnectButton"
                        enabled: !root.leaving
                        implicitHeight: 28
                        leftPadding: 10
                        rightPadding: 10
                        text: root.strings.trKey("断开连接")
                        onClicked: root.link.disconnectCamera()
                    }
                }
            }

            CameraNotices {
                Layout.fillWidth: true
                Layout.leftMargin: 14
                Layout.rightMargin: 14
                Layout.topMargin: 10
                Layout.bottomMargin: 10
                visible: root.connected && hasNotices
                link: root.link
                strings: root.strings
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                CameraConnectPanel {
                    id: connectPanel
                    anchors.fill: parent
                    visible: !root.connected
                    link: root.link
                    strings: root.strings
                }
                CameraPhotoGrid {
                    id: photoGrid
                    anchors.fill: parent
                    visible: root.connected && !root.showTether
                    link: root.link
                    strings: root.strings
                }
                CameraTetherView {
                    id: tetherView
                    anchors.fill: parent
                    visible: root.showTether
                    link: root.link
                    strings: root.strings
                    controller: root.controller
                    dataDir: root.dataDir
                    canOpenPhotos: root.canOpenPhotos
                    onOpenPhotoRequested: function(path) { root.openPhotoRequested(path) }
                }
            }

            CameraImportBar {
                Layout.fillWidth: true
                visible: root.connected && !root.showTether && (root.link.photos.count > 0 || root.link.phase === "importing")
                link: root.link
                strings: root.strings
            }
        }

        CameraPreviewOverlay {
            anchors.fill: parent
            link: root.link
            strings: root.strings
            onVisibleChanged: if (!visible) photoGrid.takeFocus()
        }
    }
}
