import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "displayColorPopup"

    required property var controller
    readonly property var loupe: controller ? controller.loupe : null

    width: 348
    modal: false
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    padding: 14

    background: Rectangle {
        color: Theme.popupSurface
        border.width: 1
        border.color: Theme.outline
        radius: Theme.radiusPopup
    }

    function syncComboIndices() {
        if (!root.loupe) return
        if (displayModeCombo.currentIndex !== root.loupe.displayProfileMode) {
            displayModeCombo.currentIndex = root.loupe.displayProfileMode
        }
        if (proofGamutCombo.currentIndex !== root.loupe.softProofGamut) {
            proofGamutCombo.currentIndex = root.loupe.softProofGamut
        }
    }

    onOpened: syncComboIndices()

    Connections {
        target: root.loupe
        function onColorProfileChanged() {
            root.syncComboIndices()
        }
    }

    FileDialog {
        id: displayIccDialog
        title: root.controller.trKey("选择 ICC 配置文件")
        nameFilters: ["ICC Profiles (*.icc *.icm)", "All Files (*)"]
        onAccepted: {
            if (root.loupe && !root.loupe.loadCustomDisplayIccUrl(selectedFile)) {
                root.syncComboIndices()
            }
        }
        onRejected: root.syncComboIndices()
    }

    FileDialog {
        id: proofIccDialog
        title: root.controller.trKey("选择 ICC 配置文件")
        nameFilters: ["ICC Profiles (*.icc *.icm)", "All Files (*)"]
        onAccepted: {
            if (root.loupe && !root.loupe.loadCustomProofIccUrl(selectedFile)) {
                root.syncComboIndices()
            }
        }
        onRejected: root.syncComboIndices()
    }

    contentItem: ColumnLayout {
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            EditorIcon {
                Layout.preferredWidth: 16
                Layout.preferredHeight: 16
                kind: "ColorProfile"
                color: Theme.accent
            }
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("显示色彩管理")
                color: Theme.foreground
                font.pixelSize: Theme.bodySize
                font.weight: Font.DemiBold
            }
            Rectangle {
                implicitWidth: protoText.implicitWidth + 10
                implicitHeight: 18
                radius: Theme.radiusPreview
                color: Theme.inputSurface
                Text {
                    id: protoText
                    anchors.centerIn: parent
                    text: root.loupe ? root.loupe.windowingProtocol : ""
                    color: Theme.muted
                    font.family: "monospace"
                    font.pixelSize: Theme.smallSize
                }
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.divider }

        // Section 1: Display Profile
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 6

            Text {
                text: root.controller.trKey("显示器色彩配置")
                color: Theme.muted
                font.pixelSize: Theme.captionSize
                font.weight: Font.Medium
            }

            DarkComboBox {
                id: displayModeCombo
                objectName: "displayProfileModeCombo"
                Layout.fillWidth: true
                model: [
                    root.controller.trKey("自动检测系统"),
                    "sRGB",
                    "Display P3",
                    "Adobe RGB",
                    root.controller.trKey("自定义 ICC")
                ]
                currentIndex: root.loupe ? root.loupe.displayProfileMode : 0
                onActivated: function(idx) {
                    if (!root.loupe) return
                    if (idx === 4 && root.loupe.customDisplayIccPath.length === 0) {
                        displayIccDialog.open()
                    } else {
                        root.loupe.setDisplayProfileMode(idx)
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("系统已检测") + ": " + (root.loupe ? root.loupe.detectedDisplayProfile : "sRGB")
                    color: Theme.muted
                    font.pixelSize: Theme.captionSize
                    elide: Text.ElideMiddle
                }

                FlatButton {
                    objectName: "refreshSystemIccButton"
                    compact: true
                    text: root.controller.trKey("刷新系统配置")
                    onClicked: if (root.loupe) root.loupe.refreshSystemColorProfile()
                }
            }

            RowLayout {
                Layout.fillWidth: true
                visible: root.loupe && (root.loupe.displayProfileMode === 4 || root.loupe.customDisplayIccPath.length > 0)
                spacing: 6

                Text {
                    Layout.fillWidth: true
                    text: root.loupe && root.loupe.customDisplayIccPath.length > 0
                          ? root.loupe.customDisplayIccPath
                          : root.controller.trKey("自定义 ICC 文件")
                    color: Theme.muted
                    font.family: "monospace"
                    font.pixelSize: Theme.smallSize
                    elide: Text.ElideMiddle
                }

                FlatButton {
                    objectName: "loadDisplayIccButton"
                    compact: true
                    text: root.controller.trKey("加载 ICC 文件")
                    onClicked: displayIccDialog.open()
                }
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.divider }

        // Section 2: Soft-Proofing
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                EditorIcon {
                    Layout.preferredWidth: 15
                    Layout.preferredHeight: 15
                    kind: "SoftProof"
                    color: root.loupe && root.loupe.softProofEnabled ? Theme.accent : Theme.muted
                }
                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("软打样") + " (S)"
                    color: Theme.foreground
                    font.pixelSize: Theme.bodySize
                    font.weight: Font.Medium
                }
                DarkSwitch {
                    objectName: "softProofSwitch"
                    checkedState: root.loupe ? root.loupe.softProofEnabled : false
                    onToggled: if (root.loupe) root.loupe.setSoftProofEnabled(checked)
                }
            }

            Text {
                text: root.controller.trKey("目标色域")
                color: Theme.muted
                font.pixelSize: Theme.captionSize
            }

            DarkComboBox {
                id: proofGamutCombo
                objectName: "softProofGamutCombo"
                Layout.fillWidth: true
                model: [
                    "sRGB",
                    "Display P3",
                    "Adobe RGB (1998)",
                    "ProPhoto RGB",
                    root.controller.trKey("自定义 ICC")
                ]
                currentIndex: root.loupe ? root.loupe.softProofGamut : 0
                onActivated: function(idx) {
                    if (!root.loupe) return
                    if (idx === 4 && root.loupe.customProofIccPath.length === 0) {
                        proofIccDialog.open()
                    } else {
                        root.loupe.setSoftProofGamut(idx)
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                visible: root.loupe && (root.loupe.softProofGamut === 4 || root.loupe.customProofIccPath.length > 0)
                spacing: 6

                Text {
                    Layout.fillWidth: true
                    text: root.loupe && root.loupe.customProofIccPath.length > 0
                          ? root.loupe.customProofIccPath
                          : root.controller.trKey("自定义 ICC 文件")
                    color: Theme.muted
                    font.family: "monospace"
                    font.pixelSize: Theme.smallSize
                    elide: Text.ElideMiddle
                }

                FlatButton {
                    objectName: "loadProofIccButton"
                    compact: true
                    text: root.controller.trKey("加载 ICC 文件")
                    onClicked: proofIccDialog.open()
                }
            }
        }

        Text {
            Layout.fillWidth: true
            visible: root.loupe && root.loupe.colorErrorMessage.length > 0
            text: root.loupe ? root.loupe.colorErrorMessage : ""
            color: Theme.danger
            font.pixelSize: Theme.captionSize
            wrapMode: Text.WordWrap
        }
    }
}
