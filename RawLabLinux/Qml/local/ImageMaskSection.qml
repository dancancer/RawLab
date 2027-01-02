import QtQuick
import QtQuick.Layouts
import RawLabLinux

// 图像蒙版的羽化和手动修改说明，下面接着与画笔组件共用的画笔设置。
ColumnLayout {
    id: root
    objectName: "imageMaskSection"
    required property var controller
    readonly property var lt: controller.localTools

    spacing: 6

    ParameterRow {
        objectName: "imageMaskFeatherRow"
        Layout.fillWidth: true
        label: root.controller.trKey("边缘羽化")
        value: root.lt.selectedComponent.rasterFeather || 0.0
        from: 0.0
        to: 100.0
        stepSize: 1.0
        defaultValue: 0.0
        decimals: 0
        unit: "%"
        onValueEdited: function(v, interactive) {
            root.lt.setImageMaskFeather(root.lt.selectedLayerIndex, root.lt.selectedComponentIndex, v, interactive)
        }
    }
    Text {
        Layout.fillWidth: true
        Layout.topMargin: 4
        text: root.controller.trKey("手动修改选区")
        color: Theme.foreground
        font.pixelSize: Theme.bodySize
        font.weight: Font.DemiBold
    }
    Text {
        Layout.fillWidth: true
        text: root.controller.trKey("在照片上涂抹即可修改选区：绘制会加入，擦除会去掉。")
        color: Theme.subtle
        font.pixelSize: Theme.captionSize
        wrapMode: Text.WordWrap
    }
    Text {
        objectName: "imageMaskBrushFullNote"
        Layout.fillWidth: true
        visible: root.lt.imageMaskBrushFull
        text: root.controller.trKey("手动笔画已达上限。请先删除不需要的画笔组件。")
        color: Theme.danger
        font.pixelSize: Theme.captionSize
        wrapMode: Text.WordWrap
    }
}
