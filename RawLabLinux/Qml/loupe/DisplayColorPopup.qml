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
        color: "#292c32"
        border.width: 1
        border.color: "#444449"
        radius: 6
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

    component DarkCombo: ComboBox {
        id: combo
        Layout.fillWidth: true
        Layout.preferredHeight: 28
        focusPolicy: Qt.NoFocus
        contentItem: Text {
            leftPadding: 8
            rightPadding: 22
            text: combo.displayText
            color: "#eeeef2"
            font.pixelSize: 12
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
        indicator: EditorIcon {
            x: combo.width - width - 6
            y: (combo.height - height) / 2
            width: 12
            height: 12
            kind: "ChevronDown"
            color: "#b1b1bc"
        }
        background: Rectangle {
            radius: 4
            color: combo.hovered ? "#2a2b30" : "#212124"
            border.width: 1
            border.color: combo.popup.visible ? "#f2ce48" : "#444449"
        }
        delegate: ItemDelegate {
            width: Math.max(0, combo.width - 8)
            height: 28
            highlighted: combo.highlightedIndex === index
            contentItem: Text {
                text: modelData
                color: highlighted ? "#f2ce48" : "#eeeef2"
                font.pixelSize: 12
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
            }
            background: Rectangle {
                radius: 3
                color: highlighted ? "#41454d" : "transparent"
            }
        }
        popup: Popup {
            y: combo.height + 2
            width: combo.width
            padding: 4
            contentItem: ListView {
                clip: true
                implicitHeight: contentHeight
                model: combo.popup.visible ? combo.delegateModel : null
                currentIndex: combo.highlightedIndex
            }
            background: Rectangle {
                radius: 5
                color: "#292c32"
                border.width: 1
                border.color: "#444449"
            }
        }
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
                color: "#f2ce48"
            }
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("显示色彩管理")
                color: "#eeeef2"
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }
            Rectangle {
                implicitWidth: protoText.implicitWidth + 10
                implicitHeight: 18
                radius: 3
                color: "#212124"
                border.width: 1
                border.color: "#444449"
                Text {
                    id: protoText
                    anchors.centerIn: parent
                    text: root.loupe ? root.loupe.windowingProtocol : ""
                    color: "#b1b1bc"
                    font.family: "monospace"
                    font.pixelSize: 10
                }
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#444449" }

        // Section 1: Display Profile
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 6

            Text {
                text: root.controller.trKey("显示器色彩配置")
                color: "#b1b1bc"
                font.pixelSize: 11
                font.weight: Font.Medium
            }

            DarkCombo {
                id: displayModeCombo
                objectName: "displayProfileModeCombo"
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
                    color: "#9a9aa6"
                    font.pixelSize: 11
                    elide: Text.ElideMiddle
                }

                Button {
                    objectName: "refreshSystemIccButton"
                    implicitHeight: 24
                    leftPadding: 8
                    rightPadding: 8
                    focusPolicy: Qt.NoFocus
                    onClicked: if (root.loupe) root.loupe.refreshSystemColorProfile()
                    contentItem: Text {
                        text: root.controller.trKey("刷新系统配置")
                        color: "#eeeef2"
                        font.pixelSize: 11
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.hovered ? "#41454d" : "#212124"
                        border.width: 1
                        border.color: "#444449"
                    }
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
                    color: "#b1b1bc"
                    font.family: "monospace"
                    font.pixelSize: 10
                    elide: Text.ElideMiddle
                }

                Button {
                    objectName: "loadDisplayIccButton"
                    implicitHeight: 24
                    leftPadding: 8
                    rightPadding: 8
                    focusPolicy: Qt.NoFocus
                    onClicked: displayIccDialog.open()
                    contentItem: Text {
                        text: root.controller.trKey("加载 ICC 文件")
                        color: "#eeeef2"
                        font.pixelSize: 11
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.hovered ? "#41454d" : "#212124"
                        border.width: 1
                        border.color: "#444449"
                    }
                }
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#444449" }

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
                    color: root.loupe && root.loupe.softProofEnabled ? "#f2ce48" : "#b1b1bc"
                }
                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("软打样") + " (S)"
                    color: "#eeeef2"
                    font.pixelSize: 12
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
                color: "#b1b1bc"
                font.pixelSize: 11
            }

            DarkCombo {
                id: proofGamutCombo
                objectName: "softProofGamutCombo"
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
                    color: "#b1b1bc"
                    font.family: "monospace"
                    font.pixelSize: 10
                    elide: Text.ElideMiddle
                }

                Button {
                    objectName: "loadProofIccButton"
                    implicitHeight: 24
                    leftPadding: 8
                    rightPadding: 8
                    focusPolicy: Qt.NoFocus
                    onClicked: proofIccDialog.open()
                    contentItem: Text {
                        text: root.controller.trKey("加载 ICC 文件")
                        color: "#eeeef2"
                        font.pixelSize: 11
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.hovered ? "#41454d" : "#212124"
                        border.width: 1
                        border.color: "#444449"
                    }
                }
            }
        }

        Text {
            Layout.fillWidth: true
            visible: root.loupe && root.loupe.colorErrorMessage.length > 0
            text: root.loupe ? root.loupe.colorErrorMessage : ""
            color: "#ffb09b"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
    }
}
