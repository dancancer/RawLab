import QtQuick
import QtQuick.Layouts
import RawLabLinux

// “选择主体”按钮、进度、下载提示和结果说明，内容都来自 SubjectMaskController。
ColumnLayout {
    id: root
    objectName: "subjectSelectRow"
    required property var controller
    readonly property var subject: controller.localTools.subject

    signal manageAiModelRequested()

    spacing: 6

    component Note: Text {
        Layout.fillWidth: true
        Layout.preferredWidth: 0
        color: "#b1b1bc"
        font.pixelSize: 11
        wrapMode: Text.Wrap
    }

    AiActionButton {
        objectName: "selectSubjectButton"
        Layout.fillWidth: true
        implicitHeight: 28
        visible: root.subject.idle
        enabled: root.subject.canSelect
        text: root.controller.trKey("选择主体")
        onClicked: root.subject.select()
    }

    Note {
        objectName: "subjectProgressText"
        visible: !root.subject.idle
        color: "#eeeef2"
        text: root.subject.progressText
    }
    AiProgressBar {
        objectName: "subjectProgressBar"
        Layout.fillWidth: true
        visible: !root.subject.idle && !root.subject.needsModel
        progress: root.subject.progress
    }
    Note {
        objectName: "subjectNoticeText"
        visible: text.length > 0
        color: "#ffb09b"
        text: root.subject.noticeText
    }
    Flow {
        Layout.fillWidth: true
        spacing: 6
        visible: !root.subject.idle || root.subject.deviceMissing
        AiActionButton {
            objectName: "subjectDownloadButton"
            primary: true
            visible: root.subject.needsModel
            text: root.controller.trKey("下载并选择")
            onClicked: root.subject.download()
        }
        AiActionButton {
            objectName: "subjectCancelButton"
            visible: !root.subject.idle
            text: root.controller.trKey("取消")
            onClicked: root.subject.cancel()
        }
        AiActionButton {
            objectName: "subjectChooseDeviceButton"
            visible: root.subject.deviceMissing
            text: root.controller.trKey("AI 降噪显卡") + "…"
            onClicked: root.manageAiModelRequested()
        }
    }
}
