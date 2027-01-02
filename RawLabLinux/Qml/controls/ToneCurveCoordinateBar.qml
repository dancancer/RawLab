import QtQuick
import QtQuick.Layouts
import RawLabLinux

// 点曲线图下方“输入 / 输出”0–255 坐标数字栏（主曲线与局部蒙版曲线共用，接入 ParameterInputGuard）。
Item {
    id: root
    required property var controller
    required property var curveTarget
    property string fieldPrefix: "curve"

    readonly property bool targetReady: curveTarget !== null && curveTarget !== undefined
    readonly property string inputTitle: controller ? controller.trKey("输入") : ""
    readonly property string outputTitle: controller ? controller.trKey("输出") : ""
    readonly property bool stackRows: width > 0 &&
        (Math.ceil(inMetrics.advanceWidth) + Math.ceil(outMetrics.advanceWidth) + 54 * 2 + 22 > width)

    implicitHeight: grid.implicitHeight

    TextMetrics {
        id: inMetrics
        font.pixelSize: Theme.captionSize + 1
        text: root.inputTitle
    }
    TextMetrics {
        id: outMetrics
        font.pixelSize: Theme.captionSize + 1
        text: root.outputTitle
    }

    component CoordinateField: Item {
        id: fieldRoot
        property string fieldTitle: ""
        property bool editable: false
        property int value: 0
        property string hoverText: "—"

        readonly property bool editingActive: valueInput.activeFocus
        property bool draftDirty: false
        property bool suppressBlurCommit: false

        signal valueCommitted(int nextByte)

        implicitWidth: row.implicitWidth
        implicitHeight: 24

        Component.onCompleted: {
            syncDisplayText()
            ParameterInputGuard.registerField(fieldRoot, valueInput, valueBox)
        }
        Component.onDestruction: {
            ParameterInputGuard.unregisterField(fieldRoot)
        }

        onVisibleChanged: if (!visible && (valueInput.activeFocus || draftDirty)) cancelInput(true)
        onEditableChanged: {
            if (!editable && (valueInput.activeFocus || draftDirty)) {
                cancelInput(true)
            } else {
                syncDisplayText()
            }
        }
        onValueChanged: syncDisplayText()
        onHoverTextChanged: if (!editable) syncDisplayText()

        function syncDisplayText() {
            if (!editable) {
                valueInput.text = hoverText
                return
            }
            if (!valueInput.activeFocus || !draftDirty) {
                valueInput.text = String(Math.round(value))
            }
        }

        function parseByteText(raw) {
            if (raw === undefined || raw === null) return NaN
            const cleaned = String(raw).trim().replace(/\u2212/g, "-")
            if (cleaned.length === 0) return NaN
            if (!/^[+-]?(?:\d+(?:[.,]\d*)?|[.,]\d+)$/.test(cleaned)) return NaN
            const num = Number(cleaned.replace(",", "."))
            return Number.isFinite(num) ? num : NaN
        }

        function clampByte(v) {
            return Math.max(0, Math.min(255, Math.round(v)))
        }

        function beginEdit() {
            if (!fieldRoot.enabled || !fieldRoot.editable) return
            valueInput.text = String(Math.round(fieldRoot.value))
            draftDirty = false
            valueInput.forceActiveFocus()
            valueInput.selectAll()
        }

        function beginEditFromGuard() {
            beginEdit()
        }

        function commitInput(clearFocus) {
            if (fieldRoot.enabled && fieldRoot.editable && draftDirty) {
                const parsed = parseByteText(valueInput.text)
                if (Number.isFinite(parsed)) {
                    const target = clampByte(parsed)
                    if (target !== fieldRoot.value) {
                        fieldRoot.valueCommitted(target)
                    }
                }
            }
            draftDirty = false
            syncDisplayText()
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
            syncDisplayText()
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
            if (!fieldRoot.enabled || !fieldRoot.editable) return
            let base = fieldRoot.value
            if (draftDirty) {
                const parsed = parseByteText(valueInput.text)
                if (Number.isFinite(parsed)) base = clampByte(parsed)
            }
            const delta = shiftHeld ? 10 : 1
            const next = clampByte(base + direction * delta)
            draftDirty = false
            if (next !== fieldRoot.value) {
                fieldRoot.valueCommitted(next)
            }
            syncDisplayText()
            valueInput.selectAll()
        }

        RowLayout {
            id: row
            anchors.fill: parent
            spacing: 5

            Text {
                objectName: fieldRoot.objectName + "_label"
                text: fieldRoot.fieldTitle
                color: fieldRoot.editable ? Theme.muted : Theme.disabledText
                font.pixelSize: Theme.captionSize + 1
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
            }

            Rectangle {
                id: valueBox
                objectName: fieldRoot.objectName + "_box"
                Layout.preferredWidth: 54
                Layout.preferredHeight: 24
                radius: Theme.radiusSmall
                color: fieldRoot.editable ? Theme.inputSurface : "#1c1c20"
                border.width: 1
                border.color: valueInput.activeFocus
                    ? Theme.accent
                    : (fieldRoot.editable
                       ? (boxHover.hovered ? Theme.muted : Theme.outline)
                       : Theme.subtleOutline)

                HoverHandler { id: boxHover }

                TextInput {
                    id: valueInput
                    objectName: fieldRoot.objectName + "_text"
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    enabled: fieldRoot.enabled && fieldRoot.editable
                    readOnly: !enabled
                    selectByMouse: true
                    activeFocusOnTab: enabled
                    clip: true
                    color: fieldRoot.editable ? Theme.foreground : Theme.disabledText
                    selectionColor: Theme.accent
                    selectedTextColor: Theme.accentText
                    font.family: "monospace"
                    font.pixelSize: Theme.captionSize + 1
                    horizontalAlignment: TextInput.AlignRight
                    verticalAlignment: TextInput.AlignVCenter

                    Accessible.role: fieldRoot.editable ? Accessible.EditableText : Accessible.StaticText
                    Accessible.name: fieldRoot.editable
                        ? fieldRoot.fieldTitle
                        : (root.controller ? root.controller.trKey("{0}数值").replace("{0}", fieldRoot.fieldTitle) : fieldRoot.fieldTitle)
                    Accessible.description: text

                    onTextEdited: fieldRoot.draftDirty = true

                    onActiveFocusChanged: {
                        ParameterInputGuard.notifyFieldFocused(fieldRoot, activeFocus)
                        if (activeFocus) {
                            text = String(Math.round(fieldRoot.value))
                            fieldRoot.draftDirty = false
                            selectAll()
                        } else if (!fieldRoot.suppressBlurCommit && fieldRoot.draftDirty) {
                            fieldRoot.commitInput(false)
                        } else {
                            fieldRoot.draftDirty = false
                            fieldRoot.syncDisplayText()
                        }
                    }

                    Keys.onReturnPressed: function(event) {
                        fieldRoot.commitInput(true)
                        event.accepted = true
                    }
                    Keys.onEnterPressed: function(event) {
                        fieldRoot.commitInput(true)
                        event.accepted = true
                    }
                    Keys.onEscapePressed: function(event) {
                        fieldRoot.cancelInput(true)
                        event.accepted = true
                    }
                    Keys.onTabPressed: function(event) {
                        ParameterInputGuard.focusAdjacent(fieldRoot, 1)
                        event.accepted = true
                    }
                    Keys.onBacktabPressed: function(event) {
                        ParameterInputGuard.focusAdjacent(fieldRoot, -1)
                        event.accepted = true
                    }
                    Keys.onUpPressed: function(event) {
                        fieldRoot.stepInput(1, (event.modifiers & Qt.ShiftModifier) !== 0)
                        event.accepted = true
                    }
                    Keys.onDownPressed: function(event) {
                        fieldRoot.stepInput(-1, (event.modifiers & Qt.ShiftModifier) !== 0)
                        event.accepted = true
                    }
                }

                MouseArea {
                    objectName: fieldRoot.objectName + "_clickCatcher"
                    anchors.fill: parent
                    visible: !valueInput.activeFocus && fieldRoot.editable
                    enabled: fieldRoot.enabled && fieldRoot.editable
                    cursorShape: Qt.IBeamCursor
                    onPressed: function(mouse) {
                        fieldRoot.beginEdit()
                        mouse.accepted = true
                    }
                }
            }
        }
    }

    GridLayout {
        id: grid
        anchors.left: parent.left
        anchors.right: parent.right
        columns: root.stackRows ? 1 : 2
        columnSpacing: 8
        rowSpacing: 4

        CoordinateField {
            id: inputCoordField
            objectName: root.fieldPrefix + "InputField"
            Layout.alignment: Qt.AlignLeft | Qt.AlignVCenter
            fieldTitle: root.inputTitle
            editable: root.targetReady && root.curveTarget.canEditCoordinates
            value: root.targetReady ? root.curveTarget.selectedInputByte : 0
            hoverText: root.targetReady ? root.curveTarget.hoverInputText : "—"
            onValueCommitted: function(nextByte) {
                if (root.targetReady) root.curveTarget.setSelectedInputByte(nextByte)
            }
        }

        CoordinateField {
            id: outputCoordField
            objectName: root.fieldPrefix + "OutputField"
            Layout.alignment: (root.stackRows ? Qt.AlignLeft : Qt.AlignRight) | Qt.AlignVCenter
            fieldTitle: root.outputTitle
            editable: root.targetReady && root.curveTarget.canEditCoordinates
            value: root.targetReady ? root.curveTarget.selectedOutputByte : 0
            hoverText: root.targetReady ? root.curveTarget.hoverOutputText : "—"
            onValueCommitted: function(nextByte) {
                if (root.targetReady) root.curveTarget.setSelectedOutputByte(nextByte)
            }
        }
    }
}
