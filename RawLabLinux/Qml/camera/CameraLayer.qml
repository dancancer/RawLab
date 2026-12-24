import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import RawLabLinux

// 主窗口里与相机有关的全部界面：工作区、任何时候都可能出现的“照片还没保存”，以及退出前的等待。
Item {
    id: root
    objectName: "cameraLayer"
    anchors.fill: parent

    required property var strings          // DevelopController，提供翻译、数据目录和当前照片
    property var controller: CameraWorkspaceController {}
    property bool canOpenPhotos: true      // 能不能换照片；为假时连按钮也不可用
    property bool editorBusy: false        // 主窗口开着对话框、正在裁切或用着局部工具，现在换照片会把操作落到新照片上
    readonly property bool opened: workspace.opened || heldDialog.opened || root.controller.quitting
    signal openPhotoRequested(string path)
    signal closed()

    function open() { workspace.open() }

    // “拍摄后自动打开编辑”：编辑器正忙时先记着最新的一张，忙完再打开。
    readonly property bool canFollow: canOpenPhotos && !editorBusy && !pointer.active && !otherPopupFocused
                                      && !heldDialog.opened && !accessDialog.opened && !controller.quitting
    // 菜单和下拉列表不算对话框，但选中的那一项同样会作用在当前照片上。它们打开时会拿走焦点。
    readonly property bool otherPopupFocused: {
        let item = root.Window.activeFocusItem
        while (item && item !== workspace.contentItem && item !== Overlay.overlay) item = item.parent
        return item !== null && item === Overlay.overlay
    }
    property string waitingShot: ""
    property string photoWhenWaiting: ""

    function followShot(path) {
        if (!root.controller.followShots) return
        waitingShot = path
        photoWhenWaiting = root.strings.currentPath
        openWaitingShot()
    }
    function openWaitingShot() {
        if (waitingShot.length === 0 || !canFollow) return
        const path = waitingShot
        waitingShot = ""
        // 等待期间用户自己换了照片或关掉了这个选项，就不再抢着打开。
        if (root.controller.followShots && root.strings.currentPath === photoWhenWaiting) root.openPhotoRequested(path)
    }
    onCanFollowChanged: Qt.callLater(openWaitingShot)

    // 只旁观整个主窗口有没有按着的键，不影响下面的控件。
    PointHandler { id: pointer; acceptedButtons: Qt.AllButtons }

    // 主窗口关闭前调用，返回 true 才真正关闭。
    function allowClose() { return root.controller.requestQuit() }

    // 首帧显示之后才开始，不拖慢启动。
    Connections {
        target: root.Window.window
        function onFrameSwapped() { root.controller.start(); enabled = false }
    }
    Connections {
        target: root.controller
        function onQuitReady() { Qt.quit() }
    }
    Connections {
        target: root.controller.usb
        ignoreUnknownSignals: true
        function onShotSaved(path) { root.followShot(path) }
    }

    FolderDialog {
        id: folderDialog
        title: root.strings.trKey("相机照片保存位置")
        onAccepted: {
            root.controller.chooseImportFolder(selectedFolder)
            if (heldDialog.opened) root.controller.usb.retryHeldPhoto()
        }
    }

    CameraWorkspace {
        id: workspace
        parent: Overlay.overlay
        controller: root.controller
        strings: root.strings
        dataDir: root.strings.dataDir
        canOpenPhotos: root.canOpenPhotos
        onChooseFolderRequested: folderDialog.open()
        onOpenPhotoRequested: function(path) {
            root.waitingShot = ""
            workspace.close()
            root.openPhotoRequested(path)
        }
        onClosed: root.closed()
    }

    CameraAccessDialog {
        id: accessDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        link: root.controller.wifi
        strings: root.strings
        onClosed: if (workspace.opened) workspace.takeFocus()
    }

    CameraHeldPhotoDialog {
        id: heldDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        link: root.controller.usb
        strings: root.strings
        folderText: root.controller.importFolderText
        quitting: root.controller.quitting
        onChooseFolderRequested: folderDialog.open()
        onClosed: if (workspace.opened) workspace.takeFocus(); else root.closed()
    }

    // 收尾通常一眨眼就完成，等得久了才出现。
    Popup {
        id: quitPopup
        objectName: "cameraQuitPopup"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: 420
        padding: 20
        modal: true
        closePolicy: Popup.NoAutoClose
        visible: root.controller.quitting && !heldDialog.visible && (quitDelay.elapsed || root.controller.quitProblem.length > 0)
        background: Rectangle { color: "#292c32"; border.width: 1; border.color: "#444449"; radius: 6 }

        Timer {
            id: quitDelay
            property bool elapsed: false
            interval: 300
            running: root.controller.quitting
            onTriggered: elapsed = true
        }

        contentItem: ColumnLayout {
            spacing: 14
            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                BusyIndicator {
                    visible: root.controller.quitProblem.length === 0
                    running: visible
                    implicitWidth: 28
                    implicitHeight: 28
                    padding: 0
                    palette.dark: "#f2ce48"
                }
                Text {
                    objectName: "cameraQuitText"
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: root.controller.quitProblem.length > 0 ? root.controller.quitProblem
                        : root.controller.usb && root.controller.usb.capturing ? root.strings.trKey("正在保存最后一张照片并断开相机…")
                        : root.strings.trKey("正在断开相机…")
                    color: root.controller.quitProblem.length > 0 ? "#ffb09b" : "#eeeef2"
                    font.pixelSize: 13
                    wrapMode: Text.WordWrap
                }
            }
            CameraButton {
                objectName: "cameraQuitConfirm"
                Layout.alignment: Qt.AlignRight
                visible: root.controller.quitProblem.length > 0
                primary: true
                text: root.strings.trKey("退出")
                onClicked: root.controller.confirmQuit()
            }
        }
    }
}
