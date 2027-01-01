import QtQuick
import RawLabLinux

// 三个自动选区按钮的自适应排列：够宽时一行；放不下时“选择主体”“选择背景”一行、“选择物体”下一行；再窄则各占一行。
Item {
    id: root
    objectName: "maskAutoSelectButtons"
    required property var controller
    readonly property var subject: controller.localTools.subject
    readonly property var object: controller.localTools.object

    readonly property real gap: 6
    readonly property real btnHeight: Theme.controlHeight
    // 额外留 2px 缓冲，避免亚像素舍入导致文字在无中文字体或长德语下触发省略号。
    readonly property real wSubject: Math.ceil(selectSubjectButton.implicitWidth) + 2
    readonly property real wBackground: Math.ceil(selectBackgroundButton.implicitWidth) + 2
    readonly property real wObject: Math.ceil(selectObjectButton.implicitWidth) + 2
    readonly property int layoutMode: {
        if (width >= wSubject + wBackground + wObject + gap * 2) return 1
        if (width >= wSubject + wBackground + gap) return 2
        return 3
    }
    readonly property real mode1Extra: Math.max(0, width - (wSubject + wBackground + wObject + gap * 2)) / 3
    readonly property real mode2Extra: Math.max(0, width - (wSubject + wBackground + gap)) / 2

    implicitHeight: layoutMode === 1
        ? btnHeight
        : (layoutMode === 2 ? btnHeight * 2 + gap : btnHeight * 3 + gap * 2)

    AiActionButton {
        id: selectSubjectButton
        objectName: "selectSubjectButton"
        focusPolicy: Qt.TabFocus
        height: root.btnHeight
        x: 0
        y: 0
        width: root.layoutMode === 1
            ? Math.floor(root.wSubject + root.mode1Extra)
            : (root.layoutMode === 2 ? Math.floor(root.wSubject + root.mode2Extra) : root.width)
        enabled: root.subject.canSelect
        text: root.controller.trKey("选择主体")
        onClicked: root.subject.select()
    }

    AiActionButton {
        id: selectBackgroundButton
        objectName: "selectBackgroundButton"
        focusPolicy: Qt.TabFocus
        height: root.btnHeight
        x: root.layoutMode === 3 ? 0 : selectSubjectButton.x + selectSubjectButton.width + root.gap
        y: root.layoutMode === 3 ? root.btnHeight + root.gap : 0
        width: root.layoutMode === 1
            ? Math.floor(root.wBackground + root.mode1Extra)
            : (root.layoutMode === 2 ? Math.max(0, root.width - x) : root.width)
        enabled: root.subject.canSelect
        text: root.controller.trKey("选择背景")
        onClicked: root.subject.selectBackground()
    }

    AiActionButton {
        id: selectObjectButton
        objectName: "selectObjectButton"
        focusPolicy: Qt.TabFocus
        height: root.btnHeight
        x: root.layoutMode === 1 ? selectBackgroundButton.x + selectBackgroundButton.width + root.gap : 0
        y: root.layoutMode === 1 ? 0 : (root.layoutMode === 2 ? root.btnHeight + root.gap : (root.btnHeight + root.gap) * 2)
        width: root.layoutMode === 1 ? Math.max(0, root.width - x) : root.width
        enabled: root.object.canSelect
        text: root.controller.trKey("选择物体")
        onClicked: root.object.select()
    }
}
