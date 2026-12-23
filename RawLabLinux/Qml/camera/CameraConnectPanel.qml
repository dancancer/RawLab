import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 还没连上相机时的页面：说明怎么接、列出找到的相机，或输入 Sony 相机的地址。
Item {
    id: root
    objectName: "cameraConnectPanel"

    required property var link
    required property var strings
    signal wifiRequested()
    readonly property bool wifi: link && link.wifi
    readonly property bool supported: !link || link.supported
    readonly property string phase: link ? link.phase : "idle"
    readonly property bool busy: phase === "scanning" || phase === "connecting"
    readonly property var steps: wifi
        ? ["在相机菜单中打开“智能手机连接”，或打开“电脑遥控”的 Wi-Fi 方式。",
           "在系统 Wi-Fi 设置中加入相机显示的网络。没有互联网是正常的。",
           "核对下面的相机地址，然后连接。"]
        : ["用 USB 线连接相机并开机。",
           "在相机菜单中把 USB 连接方式设为“电脑遥控”或 PTP/MTP，不要选“大容量存储”。",
           "点击“查找相机”，再选择要使用的相机。"]

    function focusPrimary() { (wifi ? addressField : supported ? findButton : useWifiButton).forceActiveFocus() }

    Flickable {
        anchors.fill: parent
        contentHeight: Math.max(height, column.implicitHeight + 48)
        boundsBehavior: Flickable.StopAtBounds
        clip: true

        ColumnLayout {
            id: column
            width: Math.min(parent.width - 48, 560)
            anchors.horizontalCenter: parent.horizontalCenter
            y: Math.max(24, (root.height - implicitHeight) * 0.42)
            spacing: 14

            EditorIcon {
                Layout.alignment: Qt.AlignHCenter
                Layout.preferredWidth: 44
                Layout.preferredHeight: 44
                kind: root.wifi ? "Wifi" : "CameraCalibration"
                color: "#b1b1bc"
            }

            Text {
                Layout.fillWidth: true
                text: root.wifi ? root.strings.trKey("从 Sony 相机无线导入") : root.strings.trKey("连接 USB 相机")
                color: "#eeeef2"
                font.pixelSize: 20
                font.weight: Font.DemiBold
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
            }

            Text {
                Layout.fillWidth: true
                text: root.wifi ? root.strings.trKey("浏览存储卡并导入 RAW 和 JPEG 原件。无线连接不能遥控拍摄。")
                                : root.strings.trKey("从存储卡导入照片，或在这里遥控拍摄。")
                color: "#b1b1bc"
                font.pixelSize: 13
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
            }

            CameraNotices {
                Layout.fillWidth: true
                link: root.link
                strings: root.strings
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: stepColumn.implicitHeight + 28
                visible: root.link && !root.link.notices.some(card => card.tone === "problem")
                radius: 6
                color: "#232326"
                border.width: 1
                border.color: "#36363b"

                ColumnLayout {
                    id: stepColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.margins: 14
                    spacing: 10

                    Repeater {
                        model: root.steps
                        delegate: RowLayout {
                            required property string modelData
                            required property int index
                            Layout.fillWidth: true
                            spacing: 10
                            Rectangle {
                                Layout.alignment: Qt.AlignTop
                                Layout.preferredWidth: 20
                                Layout.preferredHeight: 20
                                radius: 10
                                color: "#34332d"
                                Text { anchors.centerIn: parent; text: index + 1; color: "#f2ce48"; font.pixelSize: 11; font.weight: Font.DemiBold }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: root.strings.trKey(modelData)
                                color: "#d8d8e0"
                                font.pixelSize: 13
                                wrapMode: Text.WordWrap
                            }
                        }
                    }
                }
            }

            // Sony Wi-Fi：相机地址
            ColumnLayout {
                visible: root.wifi
                Layout.fillWidth: true
                spacing: 6

                Text { text: root.strings.trKey("相机地址"); color: "#b1b1bc"; font.pixelSize: 12 }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    TextField {
                        id: addressField
                        objectName: "cameraAddressField"
                        Layout.fillWidth: true
                        Layout.preferredHeight: 32
                        enabled: !root.busy
                        text: root.link ? root.link.address : ""
                        placeholderText: "192.168.122.1"
                        placeholderTextColor: "#787882"
                        color: "#eeeef2"
                        font.pixelSize: 13
                        font.family: "monospace"
                        selectByMouse: true
                        inputMethodHints: Qt.ImhPreferNumbers | Qt.ImhNoPredictiveText
                        Accessible.name: root.strings.trKey("相机地址")
                        onAccepted: if (connectButton.enabled) connectButton.click()
                        background: Rectangle {
                            radius: 4
                            color: "#212124"
                            border.width: 1
                            border.color: addressField.activeFocus ? "#f2ce48" : "#444449"
                        }
                    }
                    CameraButton {
                        id: connectButton
                        objectName: "cameraConnectAddressButton"
                        primary: true
                        visible: root.phase !== "connecting"
                        enabled: !root.busy && addressField.text.trim().length > 0
                        text: root.strings.trKey("连接相机")
                        onClicked: root.link.connectToAddress(addressField.text)
                    }
                }
                Flow {
                    visible: root.link && root.link.cameras.length > 0 && !root.busy
                    Layout.fillWidth: true
                    spacing: 6
                    Text { height: 26; text: root.strings.trKey("当前网络中可能的相机地址"); color: "#9a9ca8"; font.pixelSize: 11; verticalAlignment: Text.AlignVCenter }
                    Repeater {
                        model: root.wifi && root.link ? root.link.cameras : []
                        delegate: CameraButton {
                            required property var modelData
                            implicitHeight: 26
                            leftPadding: 9
                            rightPadding: 9
                            text: modelData.address
                            onClicked: addressField.text = modelData.address
                        }
                    }
                }
            }

            // USB：找到的相机
            Repeater {
                model: !root.wifi && root.link && !root.busy && root.phase !== "lost" ? root.link.cameras : []
                delegate: Rectangle {
                    required property var modelData
                    required property int index
                    objectName: "cameraFoundRow"
                    Layout.fillWidth: true
                    implicitHeight: 48
                    radius: 6
                    color: "#26282d"
                    border.width: 1
                    border.color: "#444449"
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 14
                        anchors.rightMargin: 10
                        spacing: 10
                        EditorIcon { Layout.preferredWidth: 20; Layout.preferredHeight: 20; kind: "CameraCalibration"; color: "#eeeef2" }
                        Text {
                            Layout.fillWidth: true
                            text: modelData.name
                            textFormat: Text.PlainText
                            color: "#eeeef2"
                            font.pixelSize: 13
                            font.weight: Font.Medium
                            elide: Text.ElideRight
                        }
                        CameraButton {
                            objectName: "cameraConnectButton"
                            primary: true
                            text: root.strings.trKey("连接相机")
                            onClicked: root.link.connectToCamera(index)
                        }
                    }
                }
            }

            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                spacing: 10

                BusyIndicator {
                    visible: root.busy
                    running: visible
                    implicitWidth: 26
                    implicitHeight: 26
                    palette.dark: "#f2ce48"
                }
                Text {
                    visible: root.busy
                    text: root.phase === "scanning" ? root.strings.trKey("正在查找相机…") : root.strings.trKey("正在连接相机…")
                    color: "#eeeef2"
                    font.pixelSize: 13
                }
                CameraButton {
                    objectName: "cameraCancelConnectButton"
                    visible: root.phase === "connecting"
                    text: root.strings.trKey("取消")
                    onClicked: root.link.disconnectCamera()
                }
                CameraButton {
                    objectName: "cameraReconnectButton"
                    visible: !root.wifi && root.phase === "lost"  // Wi-Fi 用上面的地址重新连接
                    primary: true
                    text: root.strings.trKey("重新连接")
                    onClicked: root.link.reconnect()
                }
                CameraButton {
                    id: findButton
                    objectName: "cameraFindButton"
                    visible: !root.wifi && !root.busy && root.supported
                    primary: root.phase !== "lost" && root.link && root.link.cameras.length === 0
                    iconKind: "Zoom"
                    text: root.strings.trKey("查找相机")
                    onClicked: root.link.findCameras()
                }
                // 这个版本没有 USB 支持，再找也找不到，能用的只有 Wi-Fi。
                CameraButton {
                    id: useWifiButton
                    objectName: "cameraUseWifiButton"
                    visible: !root.wifi && !root.busy && !root.supported
                    primary: true
                    iconKind: "Wifi"
                    text: root.strings.trKey("从 Sony 相机无线导入")
                    onClicked: root.wifiRequested()
                }
            }
        }
    }
}
