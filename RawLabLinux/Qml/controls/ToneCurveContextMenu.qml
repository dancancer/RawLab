import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 曲线画布右键菜单与顶栏重置按钮右键菜单（对齐 MaskLayerActionMenu 深色菜单样式）。
Menu {
    id: root
    objectName: "toneCurveContextMenu"
    required property var controller
    required property var curveTarget
    // "point" | "parametric" | "resetHeader"
    property string menuMode: "point"
    property int deletePointIndex: -1
    property bool showResetAll: true

    readonly property bool targetReady: curveTarget !== null && curveTarget !== undefined
    readonly property bool canInteract: controller && controller.hasPhoto &&
                                        !(controller.agent && controller.agent.takeoverLocked)

    padding: 4
    implicitWidth: Math.max(
        176,
        Math.ceil(Math.max(
            delMetrics.advanceWidth,
            resetOneMetrics.advanceWidth,
            resetAllCurvesMetrics.advanceWidth,
            resetBandsMetrics.advanceWidth,
            resetSplitsMetrics.advanceWidth,
            resetParamAllMetrics.advanceWidth
        )) + 36
    )

    function openPointMenu(anchorItem, posX, posY, interiorPtIndex) {
        menuMode = "point"
        deletePointIndex = interiorPtIndex
        if (anchorItem) popup(anchorItem, posX, posY)
        else popup()
    }

    function openParametricMenu(anchorItem, posX, posY) {
        menuMode = "parametric"
        deletePointIndex = -1
        if (anchorItem) popup(anchorItem, posX, posY)
        else popup()
    }

    function openResetHeaderMenu(anchorItem, posX, posY) {
        menuMode = "resetHeader"
        deletePointIndex = -1
        if (anchorItem) popup(anchorItem, posX, posY)
        else popup()
    }

    TextMetrics { id: delMetrics; font.pixelSize: Theme.bodySize; text: root.controller ? root.controller.trKey("删除控制点") : "" }
    TextMetrics { id: resetOneMetrics; font.pixelSize: Theme.bodySize; text: root.controller ? root.controller.trKey("重置这条曲线") : "" }
    TextMetrics { id: resetAllCurvesMetrics; font.pixelSize: Theme.bodySize; text: root.controller ? root.controller.trKey("重置全部曲线") : "" }
    TextMetrics { id: resetBandsMetrics; font.pixelSize: Theme.bodySize; text: root.controller ? root.controller.trKey("重置四段") : "" }
    TextMetrics { id: resetSplitsMetrics; font.pixelSize: Theme.bodySize; text: root.controller ? root.controller.trKey("重置分割点") : "" }
    TextMetrics { id: resetParamAllMetrics; font.pixelSize: Theme.bodySize; text: root.controller ? root.controller.trKey("全部重置") : "" }

    background: Rectangle {
        color: Theme.popupSurface
        border.width: 1
        border.color: Theme.outline
        radius: Theme.radiusControl
    }

    component CurveMenuItem: MenuItem {
        id: item
        property bool activeVisible: true
        visible: activeVisible
        height: activeVisible ? 28 : 0
        implicitHeight: activeVisible ? 28 : 0
        leftPadding: 10
        rightPadding: 10
        contentItem: Text {
            text: item.text
            color: item.enabled ? Theme.foreground : Theme.disabledText
            font.pixelSize: Theme.bodySize
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: Theme.radiusPreview
            color: item.highlighted && item.enabled ? Theme.hoverSurface : "transparent"
        }
    }

    // 点曲线菜单项
    CurveMenuItem {
        objectName: "curveMenuDeletePoint"
        activeVisible: root.menuMode === "point"
        text: root.controller ? root.controller.trKey("删除控制点") : ""
        enabled: root.canInteract && root.targetReady && root.deletePointIndex > 0
        onTriggered: if (root.targetReady && root.deletePointIndex > 0) root.curveTarget.deletePointAt(root.deletePointIndex)
    }

    CurveMenuItem {
        objectName: "curveMenuResetChannel"
        activeVisible: root.menuMode === "point" || root.menuMode === "resetHeader"
        text: root.controller ? root.controller.trKey("重置这条曲线") : ""
        enabled: root.canInteract && root.targetReady && root.curveTarget.activeTabModified
        onTriggered: if (root.targetReady) root.curveTarget.resetActiveTab()
    }

    CurveMenuItem {
        objectName: "curveMenuResetAllCurves"
        activeVisible: (root.menuMode === "point" || root.menuMode === "resetHeader") && root.showResetAll
        text: root.controller ? root.controller.trKey("重置全部曲线") : ""
        enabled: root.canInteract && root.targetReady && root.curveTarget.anyCurveModified
        onTriggered: if (root.targetReady) root.curveTarget.resetAllCurves()
    }

    // 参数曲线菜单项
    CurveMenuItem {
        objectName: "curveMenuResetBands"
        activeVisible: root.menuMode === "parametric"
        text: root.controller ? root.controller.trKey("重置四段") : ""
        enabled: root.canInteract && root.targetReady && root.curveTarget.canResetParametricBands === true
        onTriggered: if (root.targetReady && root.curveTarget.resetParametricBands) root.curveTarget.resetParametricBands()
    }

    CurveMenuItem {
        objectName: "curveMenuResetSplits"
        activeVisible: root.menuMode === "parametric"
        text: root.controller ? root.controller.trKey("重置分割点") : ""
        enabled: root.canInteract && root.targetReady && root.curveTarget.canResetParametricSplits === true
        onTriggered: if (root.targetReady && root.curveTarget.resetParametricSplits) root.curveTarget.resetParametricSplits()
    }

    CurveMenuItem {
        objectName: "curveMenuResetParametricAll"
        activeVisible: root.menuMode === "parametric"
        text: root.controller ? root.controller.trKey("全部重置") : ""
        enabled: root.canInteract && root.targetReady && root.curveTarget.activeTabModified
        onTriggered: if (root.targetReady) root.curveTarget.resetActiveTab()
    }
}
