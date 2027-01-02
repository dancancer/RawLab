import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 图层行“⋯”按钮菜单与右键菜单共用的 DarkMenu 样式菜单。
Menu {
    id: root
    objectName: "maskLayerActionMenu"
    required property var controller
    readonly property var lt: controller ? controller.localTools : null
    property int targetLayerIndex: -1

    padding: 4
    // 按当前语言最长条目自动拓宽，确保六种语言与无中文字体下都不截断。
    implicitWidth: Math.max(
        180,
        Math.ceil(Math.max(dupMetrics.advanceWidth, dupInvMetrics.advanceWidth, isoMetrics.advanceWidth)) + 44
    )

    function openForLayer(layerIdx, anchorItem, posX, posY) {
        targetLayerIndex = layerIdx
        if (anchorItem) {
            popup(anchorItem, posX, posY)
        } else {
            popup()
        }
    }

    TextMetrics {
        id: dupMetrics
        font.pixelSize: Theme.bodySize
        text: root.controller.trKey("复制图层")
    }
    TextMetrics {
        id: dupInvMetrics
        font.pixelSize: Theme.bodySize
        text: root.controller.trKey("复制并反转")
    }
    TextMetrics {
        id: isoMetrics
        font.pixelSize: Theme.bodySize
        text: "✓ " + root.controller.trKey("只看这一层")
    }

    background: Rectangle {
        color: Theme.popupSurface
        border.width: 1
        border.color: Theme.outline
        radius: Theme.radiusControl
    }

    component LayerMenuItem: MenuItem {
        id: item
        property bool checkedState: false
        implicitHeight: 28
        leftPadding: 10
        rightPadding: 10
        contentItem: RowLayout {
            spacing: 8
            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: (item.checkedState ? "✓ " : "") + item.text
                color: item.enabled ? (item.checkedState ? Theme.accent : Theme.foreground) : Theme.disabledText
                font.pixelSize: Theme.bodySize
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }
        }
        background: Rectangle {
            radius: Theme.radiusPreview
            color: item.highlighted ? Theme.hoverSurface : "transparent"
        }
    }

    LayerMenuItem {
        objectName: "maskLayerMenuDuplicate"
        text: root.controller.trKey("复制图层")
        enabled: root.lt && root.lt.canDuplicateLayer && root.targetLayerIndex >= 0
        onTriggered: if (root.lt) root.lt.duplicateLayer(root.targetLayerIndex, false)
    }

    LayerMenuItem {
        objectName: "maskLayerMenuDuplicateInvert"
        text: root.controller.trKey("复制并反转")
        enabled: root.lt && root.lt.canDuplicateLayer && root.targetLayerIndex >= 0
        onTriggered: if (root.lt) root.lt.duplicateLayer(root.targetLayerIndex, true)
    }

    MenuSeparator {
        padding: 4
        contentItem: Rectangle {
            implicitHeight: 1
            color: Theme.divider
        }
    }

    LayerMenuItem {
        objectName: "maskLayerMenuIsolate"
        text: root.controller.trKey("只看这一层")
        checkedState: root.lt && root.targetLayerIndex >= 0 && root.lt.isolatedLayerIndex === root.targetLayerIndex
        enabled: root.lt && root.targetLayerIndex >= 0 && root.lt.localMasksToolActive
        onTriggered: if (root.lt) root.lt.toggleIsolateLayer(root.targetLayerIndex)
    }
}
