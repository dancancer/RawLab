import QtQuick
import QtQuick.Shapes

// 曲线面板顶部切换栏矢量图标（参数曲线 / 白色点曲线 / 红 / 绿 / 蓝，对齐 Mac ToneCurveHeaderIconGlyph）。
Item {
    id: root
    // 0: 参数曲线，1: 白色点曲线，2: 红，3: 绿，4: 蓝
    property int kind: 1
    property bool selected: false

    implicitWidth: 15
    implicitHeight: 15

    // 参数曲线矢量图标（对角线 + 半透明包络 + S 曲线）
    Shape {
        visible: root.kind === 0
        anchors.centerIn: parent
        width: 15
        height: 15
        preferredRendererType: Shape.CurveRenderer
        antialiasing: true
        smooth: true

        ShapePath {
            strokeColor: "transparent"
            strokeWidth: 0
            fillColor: root.selected ? "#3df2ce48" : "#3dffffff"
            startX: 2.0
            startY: 13.0
            PathCubic {
                x: 13.0
                y: 2.0
                control1X: 2.0 + 11.0 * 0.42
                control1Y: 13.0 + 11.0 * 0.16
                control2X: 2.0 + 11.0 * 0.58
                control2Y: 2.0 - 11.0 * 0.16
            }
            PathLine { x: 2.0; y: 13.0 }
        }

        ShapePath {
            strokeColor: "#52ffffff"
            strokeWidth: 1.0
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            startX: 2.0
            startY: 13.0
            PathLine { x: 13.0; y: 2.0 }
        }

        ShapePath {
            strokeColor: root.selected ? "#ffffff" : "#dbdbdb"
            strokeWidth: 1.5
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            startX: 2.0
            startY: 13.0
            PathCubic {
                x: 13.0
                y: 2.0
                control1X: 2.0 + 11.0 * 0.45
                control1Y: 13.0 + 11.0 * 0.12
                control2X: 2.0 + 11.0 * 0.55
                control2Y: 2.0 - 11.0 * 0.12
            }
        }
    }

    // 白色点曲线矢量图标（弧线 + 控制点小圆点）
    Item {
        visible: root.kind === 1
        anchors.centerIn: parent
        width: 15
        height: 15

        Shape {
            anchors.fill: parent
            preferredRendererType: Shape.CurveRenderer
            antialiasing: true
            smooth: true

            ShapePath {
                strokeColor: root.selected ? "#ffffff" : "#dbdbdb"
                strokeWidth: 1.5
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                startX: 2.0
                startY: 13.0
                PathQuad {
                    x: 13.0
                    y: 2.0
                    controlX: 2.0 + 11.0 * 0.34
                    controlY: 2.0 + 11.0 * 0.28
                }
            }
        }

        Rectangle {
            x: 2.0 + 11.0 * 0.44 - 2.4
            y: 2.0 + 11.0 * 0.39 - 2.4
            width: 4.8
            height: 4.8
            radius: 2.4
            antialiasing: true
            color: "#ffffff"
            border.width: 0.8
            border.color: "#cc000000"
        }
    }

    // 红 / 绿 / 蓝实心圆点
    Rectangle {
        visible: root.kind >= 2
        anchors.centerIn: parent
        width: 10
        height: 10
        radius: 5
        antialiasing: true
        color: root.kind === 2
               ? "#eb524d"
               : (root.kind === 3 ? "#52cc66" : "#5794f5")
    }
}
