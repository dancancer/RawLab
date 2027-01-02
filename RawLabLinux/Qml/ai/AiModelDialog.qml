import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "aiModelDialog"

    required property var controller
    readonly property var ai: controller.ai
    readonly property bool modelBusy: ai.phase === AiDenoiseController.Downloading ||
                                      ai.phase === AiDenoiseController.Verifying ||
                                      ai.phase === AiDenoiseController.Installing
    property bool confirmingRemoval: false

    width: Math.min(560, parent ? parent.width - 48 : 560)
    height: Math.min(implicitHeight, parent ? parent.height - 64 : 640)
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    padding: 18

    onOpened: {
        confirmingRemoval = false
        ai.activate()
        subjectModels.refresh()
        objectModels.refresh()
    }

    background: Rectangle {
        color: Theme.popupSurface
        border.width: 1
        border.color: Theme.outline
        radius: Theme.radiusPopup
    }

    component Note: Text {
        Layout.fillWidth: true
        Layout.preferredWidth: 0
        color: Theme.muted
        font.pixelSize: Theme.captionSize
        wrapMode: Text.Wrap
    }
    component SectionTitle: Text {
        Layout.fillWidth: true
        Layout.preferredWidth: 0
        wrapMode: Text.Wrap
        color: Theme.foreground
        font.pixelSize: Theme.bodySize
        font.weight: Font.DemiBold
    }

    FileDialog {
        id: importDialog
        title: root.controller.trKey("导入模型包")
        nameFilters: ["*.tar.gz"]
        onAccepted: root.ai.importModel(selectedFile)
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("AI 降噪模型管理")
                color: "#eeeef2"
                font.pixelSize: 15
                font.weight: Font.DemiBold
            }
            AiActionButton {
                objectName: "aiDialogCloseButton"
                text: root.controller.trKey("关闭")
                onClicked: root.close()
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            implicitHeight: body.implicitHeight

            Flickable {
                id: scroller
                anchors.fill: parent
                contentHeight: body.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                // 滚动条放在对话框的右侧留白里，不遮住内容。
                ScrollBar.vertical: ScrollBar {
                    parent: scroller.parent
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.left: parent.right
                    anchors.leftMargin: 4
                    policy: scroller.contentHeight > scroller.height + 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                }

                ColumnLayout {
                    id: body
                    width: scroller.width
                    spacing: 14

                    // 模型包
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            objectName: "aiDialogStatusText"
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            text: root.ai.modelStatusText
                            color: root.ai.failed && root.ai.canInstall ? "#ffb09b" : "#eeeef2"
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                        Note {
                            objectName: "aiDialogDetailText"
                            // 没有可用显卡时，下面的显卡列表已经写了原因。
                            visible: text.length > 0 &&
                                     !(root.ai.phase === AiDenoiseController.NoHardware && root.ai.devices.length > 0)
                            text: root.ai.detailText
                        }
                        AiProgressBar {
                            Layout.fillWidth: true
                            visible: root.modelBusy || root.ai.phase === AiDenoiseController.Probing
                            progress: root.modelBusy ? root.ai.progress : -1
                        }
                        Flow {
                            Layout.fillWidth: true
                            spacing: 6
                            visible: !root.confirmingRemoval && (root.ai.canInstall || root.modelBusy || root.ai.canRemove)
                            AiActionButton {
                                objectName: "aiDialogDownloadButton"
                                primary: true
                                visible: root.ai.canInstall
                                enabled: !root.controller.exporting
                                text: root.ai.installActionText
                                onClicked: root.ai.downloadModel()
                            }
                            AiActionButton {
                                objectName: "aiDialogImportButton"
                                visible: root.ai.canInstall
                                enabled: !root.controller.exporting
                                text: root.controller.trKey("导入模型包") + "…"
                                onClicked: importDialog.open()
                            }
                            AiActionButton {
                                objectName: "aiDialogCancelButton"
                                visible: root.modelBusy
                                text: root.controller.trKey("取消")
                                onClicked: root.ai.cancelModelTask()
                            }
                            AiActionButton {
                                objectName: "aiDialogRemoveButton"
                                destructive: true
                                visible: root.ai.canRemove
                                text: root.controller.trKey("删除已下载模型")
                                onClicked: root.confirmingRemoval = true
                            }
                        }
                        Note {
                            objectName: "aiDialogImportHint"
                            visible: root.ai.canInstall
                            text: root.controller.trKey("不能联网时，可在其他电脑下载 {0}，再到这里导入。Windows 和 Linux 使用同一个模型包。").replace("{0}", root.ai.modelArchiveName)
                        }
                        TextEdit {
                            objectName: "aiDialogModelUrl"
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            visible: root.ai.canInstall
                            text: root.ai.modelUrl
                            readOnly: true
                            selectByMouse: true
                            color: "#8fb4ff"
                            selectionColor: "#5a5230"
                            font.pixelSize: 10
                            wrapMode: TextEdit.WrapAnywhere
                        }
                        Rectangle {
                            objectName: "aiRemoveConfirm"
                            Layout.fillWidth: true
                            visible: root.confirmingRemoval
                            implicitHeight: confirmColumn.implicitHeight + 20
                            radius: 6
                            color: "#2b2122"
                            border.width: 1
                            border.color: "#7a4448"
                            ColumnLayout {
                                id: confirmColumn
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.margins: 10
                                spacing: 8
                                Text {
                                    Layout.fillWidth: true
                                    Layout.preferredWidth: 0
                                    text: root.controller.trKey("确定删除已下载的 AI 降噪模型？")
                                    color: "#eeeef2"
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                }
                                Note { text: root.ai.removeConfirmText }
                                RowLayout {
                                    spacing: 6
                                    AiActionButton {
                                        objectName: "aiRemoveConfirmButton"
                                        destructive: true
                                        enabled: root.ai.canRemove
                                        text: root.controller.trKey("删除")
                                        onClicked: {
                                            root.confirmingRemoval = false
                                            root.ai.removeModel()
                                        }
                                    }
                                    AiActionButton {
                                        text: root.controller.trKey("取消")
                                        onClicked: root.confirmingRemoval = false
                                    }
                                }
                            }
                        }
                    }

                    SubjectModelSection {
                        id: subjectModels
                        Layout.fillWidth: true
                        controller: root.controller
                    }

                    ObjectModelSection {
                        id: objectModels
                        Layout.fillWidth: true
                        controller: root.controller
                    }

                    // 显卡
                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: root.ai.phase !== AiDenoiseController.UnavailableBuild
                        spacing: 6
                        RowLayout {
                            Layout.fillWidth: true
                            SectionTitle { text: root.controller.trKey("AI 降噪显卡") }
                            AiActionButton {
                                objectName: "aiRefreshDevicesButton"
                                enabled: root.ai.canSelectDevice
                                text: root.controller.trKey("重新检测")
                                onClicked: root.ai.refreshDevices()
                            }
                        }
                        Repeater {
                            model: root.ai.devices
                            delegate: Rectangle {
                                id: deviceRow
                                required property var modelData
                                // 没有可用显卡时，“自动选择”选不出任何显卡，不能显示成已选中。
                                readonly property bool selected: root.ai.selectedDevice === modelData.id &&
                                                                 (modelData.available || modelData.id.length > 0)
                                readonly property bool selectable: root.ai.canSelectDevice && modelData.available
                                objectName: "aiDeviceRow"
                                Layout.fillWidth: true
                                implicitHeight: deviceColumn.implicitHeight + 14
                                radius: 4
                                color: selected ? "#302d22" : (deviceMouse.containsMouse ? "#33363e" : "#212124")
                                border.width: 1
                                border.color: selected ? (root.ai.canSelectDevice ? "#f2ce48" : "#6b6136") : "#3b3e47"
                                ColumnLayout {
                                    id: deviceColumn
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    anchors.margins: 10
                                    spacing: 2
                                    Text {
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 0
                                        text: deviceRow.modelData.name
                                        color: deviceRow.selectable ? "#eeeef2" : "#8e919e"
                                        font.pixelSize: 12
                                        elide: Text.ElideRight
                                    }
                                    Note {
                                        visible: deviceRow.modelData.error.length > 0
                                        text: deviceRow.modelData.error
                                        color: "#ffb09b"
                                    }
                                }
                                MouseArea {
                                    id: deviceMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    enabled: deviceRow.selectable
                                    onClicked: root.ai.selectDevice(deviceRow.modelData.id)
                                }
                            }
                        }
                    }

                    // 许可
                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: root.ai.phase !== AiDenoiseController.UnavailableBuild
                        spacing: 6
                        RowLayout {
                            Layout.fillWidth: true
                            SectionTitle { text: root.controller.trKey("AI 降噪模型许可") }
                            AiActionButton {
                                objectName: "aiOpenLicenseFolderButton"
                                visible: root.ai.licenseDirectory.toString().length > 0
                                text: root.controller.trKey("打开许可文件夹")
                                onClicked: Qt.openUrlExternally(root.ai.licenseDirectory)
                            }
                        }
                        Note { text: root.controller.trKey("以下模型各自沿用原作者的许可；其中 DualDn 仅限非商业用途，不适用 RawLab 的 GPL 许可。") }
                        Repeater {
                            model: root.ai.licenses
                            delegate: ColumnLayout {
                                id: licenseBlock
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: 4
                                RowLayout {
                                    Layout.fillWidth: true
                                    Text {
                                        text: licenseBlock.modelData.title
                                        color: "#eeeef2"
                                        font.pixelSize: 11
                                        font.weight: Font.DemiBold
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: licenseBlock.modelData.url
                                        color: "#8fb4ff"
                                        font.pixelSize: 10
                                        elide: Text.ElideRight
                                        horizontalAlignment: Text.AlignRight
                                        MouseArea {
                                            anchors.fill: parent
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: Qt.openUrlExternally(licenseBlock.modelData.url)
                                        }
                                    }
                                }
                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: Math.min(92, licenseText.implicitHeight + 12)
                                    radius: 4
                                    color: "#1c1e22"
                                    Flickable {
                                        anchors.fill: parent
                                        anchors.margins: 6
                                        contentHeight: licenseText.implicitHeight
                                        clip: true
                                        boundsBehavior: Flickable.StopAtBounds
                                        ScrollBar.vertical: ScrollBar {}
                                        Text {
                                            id: licenseText
                                            width: parent.width - 8
                                            text: licenseBlock.modelData.text
                                            textFormat: Text.PlainText
                                            color: "#b1b1bc"
                                            font.family: "monospace"
                                            font.pixelSize: 10
                                            wrapMode: Text.Wrap
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
