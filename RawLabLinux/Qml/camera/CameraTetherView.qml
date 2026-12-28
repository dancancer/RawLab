import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 联机拍摄：实时取景、快门和刚拍的一张。
Item {
    id: root
    objectName: "cameraTetherView"

    required property var link
    required property var strings
    required property var controller       // CameraWorkspaceController
    required property string dataDir
    property bool canOpenPhotos: true
    signal openPhotoRequested(string path)

    readonly property bool capturing: link && link.capturing
    readonly property bool importing: link && link.phase === "importing"
    readonly property bool idle: link && link.phase === "ready"

    function takeFocus() { shutter.forceActiveFocus() }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: "#141416"

            CameraImageItem {
                id: frame
                objectName: "cameraLiveView"
                anchors.fill: parent
                anchors.margins: 16
                image: root.link ? root.link.liveFrame : undefined
            }
            Column {
                anchors.centerIn: parent
                width: Math.min(parent.width - 60, 420)
                spacing: 12
                visible: !frame.hasImage
                EditorIcon { anchors.horizontalCenter: parent.horizontalCenter; width: 40; height: 40; kind: "CameraCalibration"; color: "#848490" }
                Text {
                    objectName: "cameraLiveViewText"
                    width: parent.width
                    text: !root.link ? ""
                        : root.link.liveViewProblem.length > 0 ? root.link.liveViewProblem
                        : !root.link.canPreview ? root.strings.trKey("相机未提供实时取景，其他可用功能仍可使用。")
                        : root.link.liveView ? root.strings.trKey("正在准备取景") : root.strings.trKey("取景已暂停")
                    color: "#b1b1bc"
                    font.pixelSize: 13
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                }
            }
        }

        Rectangle { Layout.fillHeight: true; Layout.preferredWidth: 1; color: "#444449" }

        Rectangle {
            Layout.fillHeight: true
            Layout.preferredWidth: 304
            color: "#23252a"

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 16
                spacing: 14

                RowLayout {
                    Layout.fillWidth: true
                    visible: root.link && root.link.canPreview
                    Text { Layout.fillWidth: true; text: root.strings.trKey("实时取景"); color: "#eeeef2"; font.pixelSize: 13 }
                    DarkSwitch {
                        objectName: "cameraLiveViewSwitch"
                        focusPolicy: Qt.StrongFocus
                        checkedState: root.link && root.link.liveView
                        Accessible.name: root.strings.trKey("实时取景")
                        onToggled: root.link.setLiveView(checked)
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    Text {
                        Layout.fillWidth: true
                        text: root.strings.trKey("拍摄后自动打开编辑")
                        color: "#eeeef2"
                        font.pixelSize: 13
                        wrapMode: Text.WordWrap
                    }
                    DarkSwitch {
                        objectName: "cameraFollowShotsSwitch"
                        focusPolicy: Qt.StrongFocus
                        checkedState: root.controller && root.controller.followShots
                        Accessible.name: root.strings.trKey("拍摄后自动打开编辑")
                        onToggled: root.controller.followShots = checked
                    }
                }

                Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#36363b" }

                Text { text: root.strings.trKey("刚拍的照片"); color: "#b1b1bc"; font.pixelSize: 12 }
                Rectangle {
                    objectName: "cameraLatestShot"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 190
                    radius: 5
                    color: "#1c1c1e"
                    border.width: 1
                    border.color: "#36363b"

                    ThumbnailItem {
                        id: latest
                        anchors.fill: parent
                        anchors.margins: 6
                        visible: root.link && root.link.latestShot.length > 0
                        sourcePath: root.link ? root.link.latestShot : ""
                        dataDir: root.dataDir
                    }
                    Text {
                        visible: !latest.visible
                        anchors.centerIn: parent
                        width: parent.width - 32
                        text: root.strings.trKey("拍摄后，照片会显示在这里")
                        color: "#9a9ca8"
                        font.pixelSize: 12
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.WordWrap
                    }
                }
                Text {
                    objectName: "cameraLatestShotName"
                    Layout.fillWidth: true
                    visible: latest.visible
                    text: root.link ? root.link.latestShot.replace(/^.*\//, "") : ""
                    textFormat: Text.PlainText
                    color: "#eeeef2"
                    font.pixelSize: 11
                    font.family: "monospace"
                    elide: Text.ElideMiddle
                }
                CameraButton {
                    objectName: "cameraOpenLatestButton"
                    Layout.fillWidth: true
                    visible: latest.visible
                    enabled: root.canOpenPhotos
                    iconKind: "Pencil"
                    text: root.strings.trKey("打开编辑")
                    onClicked: root.openPhotoRequested(root.link.latestShot)
                }

                Item { Layout.fillHeight: true }

                Button {
                    id: shutter
                    objectName: "cameraShutterButton"
                    Layout.alignment: Qt.AlignHCenter
                    visible: root.link && root.link.canPressShutter
                    enabled: root.idle
                    implicitWidth: 72
                    implicitHeight: 72
                    hoverEnabled: true
                    focusPolicy: Qt.StrongFocus
                    Accessible.name: root.strings.trKey("拍摄一张")
                    ToolTip.visible: hovered
                    ToolTip.delay: 450
                    ToolTip.text: root.strings.trKey("拍摄一张") + " (" + root.strings.trKey("空格键") + ")"
                    onClicked: root.link.pressShutter()
                    contentItem: Item {
                        BusyIndicator { anchors.centerIn: parent; visible: root.capturing; running: visible; palette.dark: "#252110"; implicitWidth: 34; implicitHeight: 34 }
                    }
                    background: Rectangle {
                        radius: width / 2
                        color: "transparent"
                        border.width: 3
                        border.color: shutter.visualFocus ? "#7cb4f8" : "#eeeef2"
                        Rectangle {
                            anchors.fill: parent
                            anchors.margins: 7
                            radius: width / 2
                            color: !shutter.enabled ? "#8a7d3e" : (shutter.down ? "#d9b73c" : (shutter.hovered ? "#f7da6b" : "#f2ce48"))
                        }
                    }
                }
                Text {
                    objectName: "cameraShutterStatus"
                    Layout.fillWidth: true
                    // 快门按钮不可用时说明在等什么。
                    text: root.capturing ? root.strings.trKey("等待相机保存")
                        : root.importing ? root.strings.trKey("正在导入照片…") + " " + root.link.importDone + " / " + root.link.importTotal
                        : root.strings.trKey("也可以按机身快门，照片会自动保存到这里。")
                    color: root.capturing || root.importing ? "#f2ce48" : "#9a9ca8"
                    font.pixelSize: 12
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                }
            }
        }
    }
}
