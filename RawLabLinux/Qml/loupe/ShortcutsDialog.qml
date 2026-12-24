import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "shortcutsDialog"

    required property var controller

    width: Math.min(720, parent ? parent.width - 48 : 720)
    height: Math.min(750, parent ? parent.height - 64 : 750)
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    padding: 16

    background: Rectangle {
        color: "#292c32"
        border.width: 1
        border.color: "#444449"
        radius: 6
    }

    component ShortcutSection: ColumnLayout {
        property string titleText: ""
        property var items: []
        Layout.fillWidth: true
        Layout.alignment: Qt.AlignTop
        spacing: 5

        Text {
            text: titleText
            color: "#f2ce48"
            font.pixelSize: 12
            font.weight: Font.DemiBold
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: "#3f4047"
        }

        Repeater {
            model: items
            delegate: RowLayout {
                required property var modelData
                Layout.fillWidth: true
                spacing: 8

                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey(modelData.label)
                    color: "#eeeef2"
                    font.pixelSize: 12
                    elide: Text.ElideRight
                }

                Rectangle {
                    implicitWidth: keyText.implicitWidth + 12
                    implicitHeight: 20
                    radius: 3
                    color: "#212124"
                    border.width: 1
                    border.color: "#444449"

                    Text {
                        id: keyText
                        anchors.centerIn: parent
                        text: modelData.keys
                        color: "#f2ce48"
                        font.family: "monospace"
                        font.pixelSize: 10
                    }
                }
            }
        }
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            EditorIcon {
                Layout.preferredWidth: 18
                Layout.preferredHeight: 18
                kind: "Keyboard"
                color: "#f2ce48"
            }

            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("快捷键参考")
                color: "#eeeef2"
                font.pixelSize: 15
                font.weight: Font.DemiBold
            }

            Button {
                objectName: "closeShortcutsDialogButton"
                implicitHeight: 26
                leftPadding: 10
                rightPadding: 10
                focusPolicy: Qt.NoFocus
                onClicked: root.close()
                contentItem: Text {
                    text: root.controller.trKey("关闭")
                    color: "#eeeef2"
                    font.pixelSize: 12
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

        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            GridLayout {
                width: Math.max(0, root.availableWidth - 12)
                columns: 2
                columnSpacing: 22
                rowSpacing: 16

                ShortcutSection {
                    titleText: root.controller.trKey("视图与看图")
                    items: [
                        { label: "编辑", keys: "D" },
                        { label: "选片", keys: "G" },
                        { label: "纯预览", keys: "F" },
                        { label: "上一张", keys: "←" },
                        { label: "下一张", keys: "→" },
                        { label: "分屏对比", keys: "Y / Shift+Y" },
                        { label: "按住查看调整前", keys: "\\" },
                        { label: "溢出警告", keys: "J" },
                        { label: "软打样", keys: "S" },
                        { label: "照片信息", keys: "I" },
                        { label: "显示对焦点", keys: "Shift+F" },
                        { label: "适合窗口", keys: "Z / Ctrl+0" },
                        { label: "实际像素 · 100%", keys: "1 / Ctrl+1" },
                        { label: "放大", keys: "+ / Ctrl++" },
                        { label: "缩小", keys: "- / Ctrl+-" },
                        { label: "显示或收起两侧栏", keys: "Tab" },
                        { label: "文件树", keys: "Ctrl+Alt+L" },
                        { label: "调整栏", keys: "Ctrl+Alt+A" },
                        { label: "显示快捷键", keys: "? / Ctrl+/" }
                    ]
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    spacing: 14

                    ShortcutSection {
                        titleText: root.controller.trKey("编辑与工具")
                        items: [
                            { label: "撤销", keys: "Ctrl+Z" },
                            { label: "重做", keys: "Ctrl+Shift+Z / Ctrl+Y" },
                            { label: "重置全部调整", keys: "Ctrl+Shift+R" },
                            { label: "裁切与几何", keys: "R" },
                            { label: "笔刷蒙版", keys: "K" },
                            { label: "线性渐变", keys: "M" },
                            { label: "径向渐变", keys: "Shift+M" },
                            { label: "污点修复", keys: "Q" },
                            { label: "蒙版叠加显示", keys: "O" },
                            { label: "调整画笔大小 / 羽化", keys: "[ ] / { }" },
                            { label: "复制调整参数", keys: "Ctrl+Shift+C" },
                            { label: "粘贴调整参数", keys: "Ctrl+Shift+V" }
                        ]
                    }

                    ShortcutSection {
                        titleText: root.controller.trKey("选片与筛选")
                        items: [
                            { label: "星级评分 (0-5)", keys: "Alt+0 – Alt+5" },
                            { label: "留用 / 淘汰 / 清除标记", keys: "P / X / U" },
                            { label: "颜色标签 (红/黄/绿/蓝)", keys: "6 – 9" },
                            { label: "全选可见照片", keys: "Ctrl+A" }
                        ]
                    }

                    ShortcutSection {
                        titleText: root.controller.trKey("文件与导出")
                        items: [
                            { label: "打开照片", keys: "Ctrl+O" },
                            { label: "打开文件夹", keys: "Ctrl+Shift+O" },
                            { label: "从相机导入", keys: "Ctrl+Shift+I" },
                            { label: "导出照片", keys: "Ctrl+Shift+E" },
                            { label: "批量导出", keys: "Ctrl+Alt+E" },
                            { label: "退出", keys: "Ctrl+Q" }
                        ]
                    }
                }
            }
        }
    }
}
