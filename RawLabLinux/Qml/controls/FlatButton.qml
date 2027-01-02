import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// Windows 风格扁平按钮与分段选项：平时深灰底无边框，选中时暗黄底加黄字；整块亮黄仅用于对话框主按钮。
Button {
    id: control
    property bool selected: false
    property bool primary: false
    property bool destructive: false
    property bool quiet: false
    property bool compact: false
    property string iconKind: ""
    property int iconSize: 13
    property string tooltipText: ""
    property bool monospace: false

    implicitWidth: Math.max(labelText.implicitWidth, iconKind.length > 0 ? iconSize : 0) + leftPadding + rightPadding
    implicitHeight: compact ? Theme.compactHeight : Theme.controlHeight
    leftPadding: compact ? 8 : 11
    rightPadding: compact ? 8 : 11
    topPadding: 0
    bottomPadding: 0
    hoverEnabled: true
    focusPolicy: Qt.NoFocus

    ToolTip.visible: hovered && tooltipText.length > 0
    ToolTip.delay: 450
    ToolTip.text: tooltipText

    Accessible.role: Accessible.Button
    Accessible.name: text.length > 0 ? text : tooltipText
    Accessible.checked: selected

    readonly property color fgColor: {
        if (!enabled) {
            // 禁用态仍保持足够对比度（与 AI/传统降噪面板可访问性检查一致），同时明显弱于可用态。
            return primary ? "#d6c98f" : (selected ? "#d6c98f" : "#aeb0bc")
        }
        if (primary) return Theme.accentText
        if (destructive) return Theme.danger
        if (selected) return Theme.accent
        return Theme.foreground
    }

    readonly property color bgColor: {
        if (primary) {
            if (!enabled) return "#4a4326"
            if (down) return Theme.accentPressed
            if (hovered) return Theme.accentHover
            return Theme.accent
        }
        if (destructive) {
            if (!enabled) return Theme.dangerBg
            if (down || hovered) return Theme.dangerHoverBg
            return Theme.dangerBg
        }
        if (down && enabled) return Theme.pressedSurface
        if (selected) return Theme.selectedSurface
        if (hovered && enabled) return Theme.hoverSurface
        return quiet ? "transparent" : Theme.raisedSurface
    }

    contentItem: Text {
        id: labelText
        text: control.text
        color: control.fgColor
        font.family: control.monospace ? "monospace" : ""
        font.pixelSize: control.compact ? Theme.captionSize : Theme.bodySize
        font.weight: (control.primary || control.selected) ? Font.DemiBold : Font.Normal
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
        leftPadding: control.iconKind.length > 0 && control.text.length > 0 ? control.iconSize + 5 : 0

        EditorIcon {
            visible: control.iconKind.length > 0
            width: control.iconSize
            height: control.iconSize
            anchors.verticalCenter: parent.verticalCenter
            x: control.text.length > 0
               ? Math.max(0, Math.round((parent.width - parent.contentWidth - control.iconSize - 5) / 2))
               : Math.round((parent.width - width) / 2)
            kind: control.iconKind
            color: control.fgColor
        }
    }

    background: Rectangle {
        radius: Theme.radiusControl
        color: control.bgColor
    }
}
