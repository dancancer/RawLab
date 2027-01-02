import QtQuick
import QtQuick.Controls
import RawLabLinux

// 统一样式深色下拉框（替代各面板重复定义的 DarkCombo）。
ComboBox {
    id: combo
    property bool compact: false
    implicitHeight: compact ? Theme.compactHeight : Theme.controlHeight
    focusPolicy: Qt.NoFocus

    contentItem: Text {
        leftPadding: 9
        rightPadding: 22
        text: combo.displayText
        color: combo.enabled ? Theme.foreground : Theme.disabledText
        font.pixelSize: combo.compact ? Theme.captionSize : Theme.bodySize
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
    }

    indicator: EditorIcon {
        x: combo.width - width - 7
        y: (combo.height - height) / 2
        width: 11
        height: 11
        kind: "ChevronDown"
        color: combo.enabled ? Theme.muted : Theme.disabledText
    }

    background: Rectangle {
        radius: Theme.radiusControl
        color: combo.down
               ? Theme.pressedSurface
               : (combo.hovered ? Theme.hoverSurface : Theme.inputSurface)
        border.width: combo.popup.visible ? 1 : 0
        border.color: combo.popup.visible ? Theme.accent : "transparent"
    }

    delegate: ItemDelegate {
        width: Math.max(0, combo.width - 8)
        height: 28
        highlighted: combo.highlightedIndex === index
        contentItem: Text {
            text: modelData
            color: highlighted ? Theme.accent : Theme.foreground
            font.pixelSize: combo.compact ? Theme.captionSize : Theme.bodySize
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: Theme.radiusPreview
            color: highlighted ? Theme.hoverSurface : "transparent"
        }
    }

    popup: Popup {
        y: combo.height + 2
        width: combo.width
        padding: 4
        contentItem: ListView {
            clip: true
            implicitHeight: Math.min(contentHeight, 320)
            model: combo.popup.visible ? combo.delegateModel : null
            currentIndex: combo.highlightedIndex
        }
        background: Rectangle {
            radius: Theme.radiusControl
            color: Theme.popupSurface
            border.width: 1
            border.color: Theme.outline
        }
    }
}
