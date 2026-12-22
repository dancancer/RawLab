import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "menuBarRow"

    required property var controller
    property bool libraryVisible: true
    property bool inspectorVisible: true
    property bool infoVisible: false

    signal openFolderRequested()
    signal openFileRequested()
    signal quitRequested()
    signal toggleLibraryRequested()
    signal toggleInspectorRequested()
    signal toggleInfoRequested()
    signal fitRequested()
    signal actualSizeRequested()
    signal zoomInRequested()
    signal zoomOutRequested()
    signal toggleMarginRequested()
    signal aboutRequested()

    implicitHeight: 28
    color: "#303033"

    component DarkMenu: Menu {
        width: 248
        padding: 4
        background: Rectangle {
            color: "#292c32"
            border.width: 1
            border.color: "#444449"
            radius: 5
        }
    }

    component DarkMenuItem: MenuItem {
        id: item
        property string shortcutHint: ""
        implicitHeight: 28
        leftPadding: 10
        rightPadding: 10
        contentItem: RowLayout {
            spacing: 12
            Text {
                Layout.fillWidth: true
                text: (item.checkable && item.checked ? "✓ " : "") + item.text
                color: item.enabled ? (item.checkable && item.checked ? "#f2ce48" : "#eeeef2") : "#787882"
                font.pixelSize: 12
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }
            Text {
                visible: item.shortcutHint.length > 0
                text: item.shortcutHint
                color: "#b1b1bc"
                font.family: "monospace"
                font.pixelSize: 11
                verticalAlignment: Text.AlignVCenter
            }
        }
        background: Rectangle {
            radius: 3
            color: item.highlighted ? "#41454d" : "transparent"
        }
    }

    component DarkSeparator: MenuSeparator {
        padding: 4
        contentItem: Rectangle {
            implicitHeight: 1
            color: "#444449"
        }
    }

    component MenuTrigger: Button {
        id: trigger
        property Menu targetMenu: null
        implicitHeight: 24
        leftPadding: 8
        rightPadding: 8
        focusPolicy: Qt.NoFocus
        hoverEnabled: true
        onClicked: {
            if (targetMenu) {
                targetMenu.popup(trigger, 0, trigger.height + 2)
            }
        }
        contentItem: Text {
            text: trigger.text
            color: "#eeeef2"
            font.pixelSize: 12
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 3
            color: (targetMenu && targetMenu.opened) || trigger.hovered ? "#41454d" : "transparent"
        }
    }

    Row {
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: 8
        spacing: 2

        MenuTrigger {
            text: root.controller.trKey("文件")
            targetMenu: fileMenu
        }
        MenuTrigger {
            text: root.controller.trKey("编辑")
            targetMenu: editMenu
        }
        MenuTrigger {
            text: root.controller.trKey("查看")
            targetMenu: viewMenu
        }
        MenuTrigger {
            text: root.controller.trKey("帮助")
            targetMenu: helpMenu
        }
    }

    DarkMenu {
        id: fileMenu
        DarkMenuItem {
            text: root.controller.trKey("打开文件夹") + "…"
            shortcutHint: "Ctrl+O"
            onTriggered: root.openFolderRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("打开照片") + "…"
            shortcutHint: "Ctrl+Shift+O"
            onTriggered: root.openFileRequested()
        }
        DarkSeparator {}
        DarkMenuItem {
            text: root.controller.trKey("退出")
            shortcutHint: "Ctrl+Q"
            onTriggered: root.quitRequested()
        }
    }

    DarkMenu {
        id: editMenu
        DarkMenuItem {
            text: root.controller.trKey("重置全部调整")
            enabled: root.controller.hasPhoto && root.controller.hasModifiedAdjustments
            onTriggered: root.controller.resetAdjustments()
        }
    }

    DarkMenu {
        id: viewMenu
        DarkMenuItem {
            text: root.controller.trKey("文件树")
            shortcutHint: "Ctrl+Alt+L"
            checkable: true
            checked: root.libraryVisible
            onTriggered: root.toggleLibraryRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("调整栏")
            shortcutHint: "Ctrl+Alt+A"
            checkable: true
            checked: root.inspectorVisible
            onTriggered: root.toggleInspectorRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("照片信息")
            shortcutHint: "I"
            checkable: true
            checked: root.infoVisible
            enabled: root.controller.hasPhoto
            onTriggered: root.toggleInfoRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("查看调整前")
            shortcutHint: "\\"
            checkable: true
            checked: root.controller.comparingBefore
            enabled: root.controller.hasPhoto
            onTriggered: root.controller.setComparingBefore(!root.controller.comparingBefore)
        }
        DarkSeparator {}
        DarkMenuItem {
            text: root.controller.trKey("适合窗口")
            shortcutHint: "Ctrl+0"
            enabled: root.controller.hasPhoto
            onTriggered: root.fitRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("实际像素 · 100%")
            shortcutHint: "Z"
            enabled: root.controller.hasPhoto
            onTriggered: root.actualSizeRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("放大")
            shortcutHint: "Ctrl++"
            enabled: root.controller.hasPhoto
            onTriggered: root.zoomInRequested()
        }
        DarkMenuItem {
            text: root.controller.trKey("缩小")
            shortcutHint: "Ctrl+-"
            enabled: root.controller.hasPhoto
            onTriggered: root.zoomOutRequested()
        }
        DarkSeparator {}
        DarkMenuItem {
            text: root.controller.trKey("照片四周留白")
            checkable: true
            checked: root.controller.canvasMargin > 0
            onTriggered: root.toggleMarginRequested()
        }
    }

    DarkMenu {
        id: helpMenu
        DarkMenuItem {
            text: root.controller.trKey("关于 RawLab")
            onTriggered: root.aboutRequested()
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: "#3b3b40"
    }
}
