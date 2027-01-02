pragma Singleton
import QtQuick

// 集中定义 Linux 端颜色、圆角、字号与基础间距（对齐 Windows Controls.xaml 与 Mac 布局节奏）。
QtObject {
    // 表面色
    readonly property color windowBg: "#181a1e"
    readonly property color canvasSurface: "#1c1c1e"
    readonly property color treeSurface: "#232326"
    readonly property color dockSurface: "#232326"
    readonly property color raisedSurface: "#303033"
    readonly property color inputSurface: "#212124"
    readonly property color popupSurface: "#292c32"
    readonly property color overlaySurface: "#e623252a"
    readonly property color hoverSurface: "#41454d"
    readonly property color pressedSurface: "#515662"
    readonly property color selectedSurface: "#34332d"
    readonly property color progressSurface: "#38383d"

    // 边框与分隔线
    readonly property color outline: "#444449"
    readonly property color subtleOutline: "#36363b"
    readonly property color divider: "#35353a"

    // 文字与强调色
    readonly property color foreground: "#eeeef2"
    readonly property color muted: "#b1b1bc"
    readonly property color subtle: "#848490"
    readonly property color disabledText: "#6c6d78"
    readonly property color accent: "#f2ce48"
    readonly property color accentHover: "#f7da6b"
    readonly property color accentPressed: "#d9b73c"
    readonly property color accentText: "#252110"
    readonly property color accentBorder: "#8cf2ce48"
    readonly property color danger: "#ffb09b"
    readonly property color dangerBg: "#2b2122"
    readonly property color dangerHoverBg: "#42282a"
    readonly property color dangerBorder: "#7a4448"
    readonly property color success: "#7ee08f"

    // 圆角
    readonly property int radiusControl: 5
    readonly property int radiusSmall: 4
    readonly property int radiusPreview: 3
    readonly property int radiusPopup: 6

    // 字号（对齐 Controls.xaml：正文 13，说明 11）
    readonly property int bodySize: 13
    readonly property int captionSize: 11
    readonly property int smallSize: 10
    readonly property int titleSize: 15
    readonly property int emptyTitleSize: 24

    // 常用尺寸与间距
    readonly property int controlHeight: 28
    readonly property int compactHeight: 26
    readonly property int sectionHeaderHeight: 31
    readonly property int panelPadding: 10
    readonly property int rowSpacing: 8
    readonly property int sliderTrackHeight: 3
    readonly property int sliderThumbSize: 12
}
