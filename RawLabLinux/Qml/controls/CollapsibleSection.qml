import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 公用可折叠分区控件：对齐 Mac 分区样式（顶部分隔细线、左箭头、白色粗体标题、右侧改过黄点，无外框）。
ColumnLayout {
    id: root
    property string title: ""
    property string badgeText: ""
    property string summaryText: ""
    property string headerObjectName: ""
    property string tooltipText: ""
    property bool expanded: true
    property bool collapsible: true
    property bool modified: false
    property bool showTopDivider: true
    property int contentSpacing: 8
    property alias headerTrailing: trailingRow.data
    default property alias content: bodyCol.data

    signal toggled(bool nextExpanded)

    spacing: 0

    Rectangle {
        visible: root.showTopDivider
        Layout.fillWidth: true
        Layout.preferredHeight: 1
        color: Theme.divider
    }

    RowLayout {
        Layout.fillWidth: true
        Layout.preferredHeight: Theme.sectionHeaderHeight
        spacing: 4

        Button {
            id: headerBtn
            objectName: root.headerObjectName
            Layout.fillWidth: true
            Layout.fillHeight: true
            padding: 0
            leftPadding: 2
            rightPadding: 4
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            onClicked: {
                if (!root.collapsible) return
                const next = !root.expanded
                root.expanded = next
                root.toggled(next)
            }

            ToolTip.visible: hovered && (root.tooltipText.length > 0)
            ToolTip.delay: 450
            ToolTip.text: root.tooltipText

            Accessible.role: Accessible.Button
            Accessible.name: root.title
            Accessible.checkable: root.collapsible
            Accessible.checked: root.expanded

            contentItem: RowLayout {
                spacing: 6

                EditorIcon {
                    visible: root.collapsible
                    Layout.preferredWidth: 10
                    Layout.preferredHeight: 10
                    kind: "ChevronDown"
                    rotation: root.expanded ? 0 : -90
                    color: Theme.muted
                }

                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: root.title
                    color: Theme.foreground
                    font.pixelSize: Theme.bodySize
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    verticalAlignment: Text.AlignVCenter
                }

                Rectangle {
                    visible: root.badgeText.length > 0
                    implicitWidth: badgeLabel.implicitWidth + 8
                    implicitHeight: 16
                    radius: Theme.radiusPreview
                    color: Theme.raisedSurface

                    Text {
                        id: badgeLabel
                        anchors.centerIn: parent
                        text: root.badgeText
                        color: Theme.muted
                        font.pixelSize: Theme.smallSize
                        font.weight: Font.Medium
                    }
                }

                Text {
                    visible: !root.expanded && root.summaryText.length > 0
                    text: root.summaryText
                    color: Theme.muted
                    font.family: "monospace"
                    font.pixelSize: Theme.captionSize
                    elide: Text.ElideRight
                    Layout.maximumWidth: 96
                    verticalAlignment: Text.AlignVCenter
                }

                Rectangle {
                    objectName: root.headerObjectName.length > 0 ? (root.headerObjectName + "_modifiedDot") : ""
                    visible: root.modified
                    Layout.preferredWidth: 5
                    Layout.preferredHeight: 5
                    radius: 2.5
                    color: Theme.accent
                }
            }

            background: Rectangle {
                radius: Theme.radiusSmall
                color: root.collapsible && headerBtn.down
                       ? Theme.pressedSurface
                       : (root.collapsible && headerBtn.hovered ? Theme.hoverSurface : "transparent")
            }
        }

        RowLayout {
            id: trailingRow
            spacing: 4
        }
    }

    ColumnLayout {
        id: bodyCol
        visible: root.expanded
        Layout.fillWidth: true
        Layout.topMargin: 4
        Layout.bottomMargin: 8
        spacing: root.contentSpacing
    }
}
