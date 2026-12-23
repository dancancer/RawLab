import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// Sony“访问验证”：先核对相机密钥指纹，再输入相机屏幕上的用户名和密码。
Popup {
    id: root
    objectName: "cameraAccessDialog"

    required property var link
    required property var strings
    readonly property var prompt: link ? link.accessPrompt : ({})
    readonly property bool changed: Boolean(prompt.changed)

    width: 460
    modal: true
    focus: true
    padding: 18
    closePolicy: Popup.CloseOnEscape
    visible: prompt.fingerprint !== undefined

    function submit() {
        if (!submitButton.enabled) return
        const password = passwordField.text
        passwordField.clear()
        link.submitAccess(userField.text, password)
    }

    onAboutToShow: {
        userField.text = prompt.user || ""
        passwordField.clear()
        passwordField.shown = false
        confirmed.checked = false
    }
    onOpened: (userField.text.length > 0 ? passwordField : userField).forceActiveFocus()
    onClosed: {
        passwordField.clear()
        if (link && link.accessPrompt.fingerprint !== undefined) link.cancelAccess()
    }

    background: Rectangle { color: "#292c32"; border.width: 1; border.color: "#444449"; radius: 6 }

    component FieldLabel: Text { Layout.fillWidth: true; Layout.bottomMargin: -7; color: "#b1b1bc"; font.pixelSize: 12; wrapMode: Text.WordWrap }
    component Field: TextField {
        id: field
        Layout.fillWidth: true
        Layout.preferredHeight: 32
        color: "#eeeef2"
        font.pixelSize: 13
        selectByMouse: true
        onAccepted: root.submit()
        background: Rectangle { radius: 4; color: "#212124"; border.width: 1; border.color: field.activeFocus ? "#f2ce48" : "#444449" }
    }

    contentItem: ColumnLayout {
        spacing: 12

        Text {
            Layout.fillWidth: true
            text: root.strings.trKey("相机访问验证")
            color: "#eeeef2"
            font.pixelSize: 15
            font.weight: Font.DemiBold
        }
        Text {
            objectName: "cameraAccessGuide"
            Layout.fillWidth: true
            text: root.changed ? root.strings.trKey("相机密钥指纹已变化，请与相机屏幕重新核对后再输入凭据。")
                               : root.strings.trKey("请在相机“访问验证信息”菜单中查看用户名与密码，并在核对下方指纹后输入。")
            color: root.changed ? "#ffb09b" : "#b1b1bc"
            font.pixelSize: 13
            wrapMode: Text.WordWrap
        }

        Text { text: root.strings.trKey("相机密钥指纹（请与相机屏幕核对）"); color: "#b1b1bc"; font.pixelSize: 12; Layout.fillWidth: true; wrapMode: Text.WordWrap }
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: fingerprintText.implicitHeight + 20
            radius: 4
            color: "#1c1c1e"
            border.width: 1
            border.color: root.changed ? "#a0584a" : "#444449"
            TextEdit {
                id: fingerprintText
                objectName: "cameraAccessFingerprint"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.margins: 10
                text: root.prompt.fingerprint || ""
                color: "#f2ce48"
                font.family: "monospace"
                font.pixelSize: 13
                wrapMode: TextEdit.WrapAnywhere
                readOnly: true
                selectByMouse: true
                selectionColor: "#4b5b78"
            }
        }
        Text {
            objectName: "cameraAccessMismatch"
            Layout.fillWidth: true
            text: root.strings.trKey("如果不一致，请点“取消”，不要输入密码。连上的可能不是你的相机。")
            color: "#d8d8e0"
            font.pixelSize: 12
            wrapMode: Text.WordWrap
        }
        CheckBox {
            id: confirmed
            objectName: "cameraAccessConfirm"
            Layout.fillWidth: true
            padding: 0
            focusPolicy: Qt.StrongFocus
            text: root.strings.trKey("指纹与相机屏幕上的一致")
            contentItem: Text {
                leftPadding: confirmed.indicator.width + 8
                text: confirmed.text
                color: "#eeeef2"
                font.pixelSize: 13
                verticalAlignment: Text.AlignVCenter
                wrapMode: Text.WordWrap
            }
            indicator: Rectangle {
                y: (confirmed.height - height) / 2
                width: 18
                height: 18
                radius: 4
                color: confirmed.checked ? "#f2ce48" : "#212124"
                border.width: confirmed.visualFocus ? 2 : 1
                border.color: confirmed.visualFocus ? "#7cb4f8" : "#5a5c66"
                EditorIcon { visible: confirmed.checked; anchors.centerIn: parent; width: 11; height: 11; kind: "Check"; color: "#252110" }
            }
        }

        Text {
            objectName: "cameraAccessRejected"
            visible: Boolean(root.prompt.rejected)
            Layout.fillWidth: true
            text: root.strings.trKey("访问验证失败，请核对相机屏幕中的用户名与密码。")
            color: "#ffb09b"
            font.pixelSize: 12
            wrapMode: Text.WordWrap
        }
        FieldLabel { text: root.strings.trKey("用户名") }
        Field {
            id: userField
            objectName: "cameraAccessUser"
            Accessible.name: root.strings.trKey("用户名")
            inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
        }
        FieldLabel { text: root.strings.trKey("密码") }
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Field {
                id: passwordField
                objectName: "cameraAccessPassword"
                property bool shown: false
                Accessible.name: root.strings.trKey("密码")
                Accessible.passwordEdit: true
                echoMode: shown ? TextInput.Normal : TextInput.Password
                inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
            }
            ToolbarIconButton {
                iconKind: "Eye"
                active: passwordField.shown
                focusPolicy: Qt.TabFocus
                tooltipText: passwordField.shown ? root.strings.trKey("隐藏密码") : root.strings.trKey("显示密码")
                Accessible.name: tooltipText
                onClicked: passwordField.shown = !passwordField.shown
            }
        }
        Text {
            Layout.fillWidth: true
            text: root.strings.trKey("连接成功后会记住用户名和指纹。密码只保留到退出 RawLab，不写入磁盘。")
            color: "#9a9ca8"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }

        CameraButton {
            objectName: "cameraAccessForget"
            visible: Boolean(root.prompt.user)
            text: root.strings.trKey("忘记已保存凭据")
            onClicked: root.link.forgetAccess()
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 4
            spacing: 8
            Item { Layout.fillWidth: true }
            CameraButton { objectName: "cameraAccessCancel"; text: root.strings.trKey("取消"); onClicked: root.link.cancelAccess() }
            CameraButton {
                id: submitButton
                objectName: "cameraAccessSubmit"
                primary: true
                enabled: confirmed.checked && userField.text.trim().length > 0 && passwordField.text.length > 0
                text: root.strings.trKey("连接相机")
                onClicked: root.submit()
            }
        }
    }
}
