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
            return primary ? "#8e8868" : (selected ? "#9f8f4d" : Theme.disabledText)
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

    contentItem: RowLayout {
        spacing: control.iconKind.length > 0 && control.text.length > 0 ? 5 : 0

        Item { Layout.fillWidth: true; visible: control.iconKind.length > 0 }

        EditorIcon {
            visible: control.iconKind.length > 0
            Layout.preferredWidth: control.iconSize
            Layout.preferredHeight: control.iconSize
            kind: control.iconKind
            color: control.fgColor
        }

        Text {
            visible: control.text.length > 0
            Layout.fillWidth: control.iconKind.length === 0
            Layout.preferredWidth: control.iconKind.length === 0 ? 0 : implicitWidth
            text: control.text
            color: control.fgColor
            font.family: control.monospace ? "monospace" : ""
            font.pixelSize: control.compact ? Theme.captionSize : Theme.bodySize
            font.weight: (control.primary || control.selected) ? Font.DemiBold : Font.Normal
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }

        Item { Layout.fillWidth: true; visible: control.iconKind.length > 0 }
    }

    background: Rectangle {
        radius: Theme.radiusControl
        color: control.bgColor
    }
}
