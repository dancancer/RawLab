import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Item {
    id: root
    // 保留 iconKind 属性兼容已有调用方，界面上不再在名称前显示图标。
    property string iconKind: ""
    property color swatchColor: "transparent"
    property string label: ""
    property real value: 0.0
    property real from: -100.0
    property real to: 100.0
    property real stepSize: 0.5
    property real keyStep: 0.0
    property real shiftKeyStep: 0.0
    property real defaultValue: 0.0
    property int decimals: 1
    property string unit: ""
    property bool interactiveEnabled: true
    property bool wrapLabel: false

    readonly property bool editingActive: valueInput.activeFocus
    property bool draftDirty: false
    property bool suppressBlurCommit: false

    signal valueEdited(real newValue, bool interactive)

    readonly property bool modified: Math.abs(value - defaultValue) > 0.005
    readonly property real originRatio: (to > from)
        ? Math.max(0.0, Math.min(1.0, (defaultValue - from) / (to - from)))
        : 0.0
    readonly property real valueRatio: (to > from)
        ? Math.max(0.0, Math.min(1.0, (slider.value - from) / (to - from)))
        : 0.0

    implicitHeight: col.implicitHeight
    opacity: enabled ? 1.0 : 0.4

    Component.onCompleted: {
        syncDisplayText()
        ParameterInputGuard.registerField(root, valueInput, valueBox)
    }
    Component.onDestruction: {
        ParameterInputGuard.unregisterField(root)
    }

    onVisibleChanged: if (!visible && (valueInput.activeFocus || draftDirty)) cancelInput(true)
    onEnabledChanged: if (!enabled && (valueInput.activeFocus || draftDirty)) cancelInput(true)
    onInteractiveEnabledChanged: if (!interactiveEnabled && (valueInput.activeFocus || draftDirty)) cancelInput(true)
    onValueChanged: syncDisplayText()
    onDecimalsChanged: syncDisplayText()
    onFromChanged: syncDisplayText()

    function formatNumber(v) {
        const factor = Math.pow(10, decimals)
        const rounded = Math.round(v * factor) / factor
        const clean = Math.abs(rounded) < 0.0005 ? 0.0 : rounded
        const prefix = (clean > 0.0005 && from < 0) ? "+" : ""
        return prefix + Number(clean).toFixed(decimals)
    }

    function formatValue(v) {
        const num = formatNumber(v)
        return unit.length > 0 ? (num + " " + unit) : num
    }

    function syncDisplayText() {
        if (!valueInput.activeFocus || !draftDirty) {
            valueInput.text = formatNumber(slider.pressed ? slider.value : root.value)
        }
    }

    function parseInputText(raw) {
        if (raw === undefined || raw === null) return NaN
        const cleaned = String(raw).trim().replace(/\u2212/g, "-")
        if (cleaned.length === 0) return NaN
        if (!/^[+-]?(?:\d+(?:[.,]\d*)?|[.,]\d+)$/.test(cleaned)) return NaN
        const num = Number(cleaned.replace(",", "."))
        return Number.isFinite(num) ? num : NaN
    }

    function clampAndSnap(v) {
        const clamped = Math.max(root.from, Math.min(root.to, v))
        const factor = Math.pow(10, Math.max(0, root.decimals))
        const snapped = Math.round(clamped * factor) / factor
        const bounded = Math.max(root.from, Math.min(root.to, snapped))
        return Math.abs(bounded) < 0.0005 ? 0.0 : bounded
    }

    function effectiveKeyStep(shiftHeld) {
        if (shiftHeld && root.shiftKeyStep > 0.0) return root.shiftKeyStep
        if (!shiftHeld && root.keyStep > 0.0) return root.keyStep
        // 对齐 Mac ParameterPrecision：色温 K 为 10/100，两位小数为 0.01/0.1，一位小数为 0.1/1.0，整数为 stepSize / 10*stepSize。
        if (root.unit === "K") return shiftHeld ? 100.0 : 10.0
        if (root.decimals >= 2) return shiftHeld ? 0.1 : 0.01
        if (root.decimals === 1) return shiftHeld ? 1.0 : Math.min(root.stepSize > 0.0 ? root.stepSize : 0.1, 0.1)
        const base = Math.max(1.0, root.stepSize)
        return shiftHeld ? Math.max(10.0, base * 10.0) : base
    }

    function beginEdit() {
        if (!root.enabled || !root.interactiveEnabled) return
        valueInput.text = formatNumber(root.value)
        draftDirty = false
        valueInput.forceActiveFocus()
        valueInput.selectAll()
    }

    function beginEditFromGuard() {
        beginEdit()
    }

    function commitInput(clearFocus) {
        if (root.enabled && root.interactiveEnabled && draftDirty) {
            const parsed = parseInputText(valueInput.text)
            if (Number.isFinite(parsed)) {
                const target = clampAndSnap(parsed)
                if (Math.abs(target - root.value) > 1e-6) {
                    root.valueEdited(target, false)
                }
            }
        }
        draftDirty = false
        valueInput.text = formatNumber(root.value)
        if (clearFocus && valueInput.activeFocus) {
            suppressBlurCommit = true
            valueInput.focus = false
            suppressBlurCommit = false
        }
    }

    function commitFromGuard(clearFocus) {
        commitInput(clearFocus)
    }

    function cancelInput(clearFocus) {
        draftDirty = false
        valueInput.text = formatNumber(root.value)
        if (clearFocus && valueInput.activeFocus) {
            suppressBlurCommit = true
            valueInput.focus = false
            suppressBlurCommit = false
        }
    }

    function cancelFromGuard(clearFocus) {
        cancelInput(clearFocus)
    }

    function stepInput(direction, shiftHeld) {
        if (!root.enabled || !root.interactiveEnabled) return
        let base = root.value
        if (draftDirty) {
            const parsed = parseInputText(valueInput.text)
            if (Number.isFinite(parsed)) {
                base = clampAndSnap(parsed)
            }
        }
        const delta = effectiveKeyStep(shiftHeld)
        const next = clampAndSnap(base + direction * delta)
        draftDirty = false
        if (Math.abs(next - root.value) > 1e-6) {
            root.valueEdited(next, false)
        }
        valueInput.text = formatNumber(root.value)
        valueInput.selectAll()
    }

    ColumnLayout {
        id: col
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 4

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Rectangle {
                visible: root.swatchColor.a > 0.0
                Layout.preferredWidth: 8
                Layout.preferredHeight: 8
                Layout.alignment: Qt.AlignVCenter
                radius: 4
                color: root.swatchColor
            }

            Item {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                implicitHeight: Math.max(22, labelText.implicitHeight)

                Text {
                    id: labelText
                    objectName: "parameterRowLabel"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.label
                    elide: root.wrapLabel ? Text.ElideNone : Text.ElideRight
                    wrapMode: root.wrapLabel ? Text.Wrap : Text.NoWrap
                    font.pixelSize: Theme.bodySize
                    // 名称始终保持白色，改过时只让数值变黄。
                    color: Theme.foreground
                }

                MouseArea {
                    anchors.fill: parent
                    enabled: root.enabled && root.interactiveEnabled
                    onDoubleClicked: {
                        ParameterInputGuard.cancelAll()
                        root.valueEdited(root.defaultValue, false)
                    }
                }
            }

            RowLayout {
                spacing: 4
                Layout.alignment: Qt.AlignVCenter

                Rectangle {
                    id: valueBox
                    objectName: "parameterRowValueBox"
                    Layout.preferredWidth: 58
                    Layout.preferredHeight: 22
                    radius: Theme.radiusSmall
                    color: Theme.inputSurface
                    border.width: 1
                    border.color: valueInput.activeFocus
                        ? Theme.accent
                        : (boxHover.hovered && root.enabled && root.interactiveEnabled ? Theme.muted : Theme.outline)

                    HoverHandler { id: boxHover }

                    TextInput {
                        id: valueInput
                        objectName: "parameterRowValueText"
                        anchors.fill: parent
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6
                        enabled: root.enabled && root.interactiveEnabled
                        readOnly: !enabled
                        selectByMouse: true
                        activeFocusOnTab: true
                        clip: true
                        color: root.modified ? Theme.accent : Theme.foreground
                        selectionColor: Theme.accent
                        selectedTextColor: Theme.accentText
                        font.family: "monospace"
                        font.pixelSize: Theme.captionSize
                        horizontalAlignment: TextInput.AlignRight
                        verticalAlignment: TextInput.AlignVCenter

                        Accessible.role: Accessible.EditableText
                        Accessible.name: root.label

                        onTextEdited: root.draftDirty = true

                        onActiveFocusChanged: {
                            ParameterInputGuard.notifyFieldFocused(root, activeFocus)
                            if (activeFocus) {
                                text = root.formatNumber(root.value)
                                root.draftDirty = false
                                selectAll()
                            } else {
                                if (!root.suppressBlurCommit && root.draftDirty) {
                                    root.commitInput(false)
                                } else {
                                    root.draftDirty = false
                                    text = root.formatNumber(root.value)
                                }
                            }
                        }

                        Keys.onReturnPressed: function(event) {
                            root.commitInput(true)
                            event.accepted = true
                        }
                        Keys.onEnterPressed: function(event) {
                            root.commitInput(true)
                            event.accepted = true
                        }
                        Keys.onEscapePressed: function(event) {
                            root.cancelInput(true)
                            event.accepted = true
                        }
                        Keys.onTabPressed: function(event) {
                            ParameterInputGuard.focusAdjacent(root, 1)
                            event.accepted = true
                        }
                        Keys.onBacktabPressed: function(event) {
                            ParameterInputGuard.focusAdjacent(root, -1)
                            event.accepted = true
                        }
                        Keys.onUpPressed: function(event) {
                            root.stepInput(1, (event.modifiers & Qt.ShiftModifier) !== 0)
                            event.accepted = true
                        }
                        Keys.onDownPressed: function(event) {
                            root.stepInput(-1, (event.modifiers & Qt.ShiftModifier) !== 0)
                            event.accepted = true
                        }
                    }

                    // 未聚焦时单击直接进入编辑并全选现有数字，避免鼠标按下把选区清掉。
                    MouseArea {
                        objectName: "parameterRowClickCatcher"
                        anchors.fill: parent
                        visible: !valueInput.activeFocus
                        enabled: root.enabled && root.interactiveEnabled
                        cursorShape: Qt.IBeamCursor
                        onPressed: function(mouse) {
                            root.beginEdit()
                            mouse.accepted = true
                        }
                    }
                }

                Text {
                    objectName: "parameterRowUnitText"
                    visible: root.unit.length > 0
                    text: root.unit
                    color: Theme.muted
                    font.pixelSize: Theme.captionSize
                    Layout.minimumWidth: 14
                    verticalAlignment: Text.AlignVCenter
                }
            }
        }

        Slider {
            id: slider
            property bool movedDuringDrag: false
            Layout.fillWidth: true
            implicitHeight: 16
            from: root.from
            to: root.to
            stepSize: root.stepSize
            enabled: root.enabled && root.interactiveEnabled
            focusPolicy: Qt.NoFocus

            Binding {
                target: slider
                property: "value"
                value: root.value
                when: !slider.pressed
                restoreMode: Binding.RestoreNone
            }

            onValueChanged: {
                if (slider.pressed) root.syncDisplayText()
            }

            onMoved: {
                movedDuringDrag = true
                root.valueEdited(slider.value, true)
            }
            onPressedChanged: {
                if (pressed) {
                    ParameterInputGuard.commitAll()
                    movedDuringDrag = false
                } else if (movedDuringDrag) {
                    movedDuringDrag = false
                    root.valueEdited(slider.value, false)
                }
            }

            background: Item {
                x: slider.leftPadding
                y: slider.topPadding + slider.availableHeight / 2 - height / 2
                width: slider.availableWidth
                height: 12

                // 灰色轨道（不画黄色填充段），默认值位置留一个小圆点。
                Rectangle {
                    id: track
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width
                    height: Theme.sliderTrackHeight
                    radius: Theme.sliderTrackHeight / 2.0
                    color: Theme.outline

                    Rectangle {
                        objectName: "parameterRowOriginDot"
                        x: Math.round(root.originRatio * parent.width) - 2.5
                        anchors.verticalCenter: parent.verticalCenter
                        width: 5
                        height: 5
                        radius: 2.5
                        color: Theme.muted
                    }
                }
            }

            handle: Rectangle {
                x: slider.leftPadding + slider.visualPosition * (slider.availableWidth - width)
                y: slider.topPadding + slider.availableHeight / 2 - height / 2
                width: Theme.sliderThumbSize
                height: Theme.sliderThumbSize
                radius: Theme.sliderThumbSize / 2.0
                color: slider.pressed ? "#ffffff" : Theme.foreground
                border.width: 1
                border.color: Theme.canvasSurface
            }
        }
    }
}
