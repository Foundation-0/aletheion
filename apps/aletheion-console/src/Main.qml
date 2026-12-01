// aletheion-console — DP-3 ScreenPad Plus layout (1920x550 logical, ~1896x500 usable).
// Left: razor-sharp libvterm terminal with a 26 px command strip.
// Right: collapsible tactile deck — brightness, stage remote, voice, swarm status.
import QtQuick
import QtQuick.Layouts
import QtQuick.Window
import Aletheion.Console

Window {
    id: root
    width: 1896
    height: 500
    minimumWidth: 720
    minimumHeight: 240
    visible: true
    color: "transparent"
    title: term.title.length > 0 ? "Aletheion Console — " + term.title : "Aletheion Console"

    readonly property string mono: "JetBrainsMono Nerd Font"
    readonly property color obsidian: Qt.rgba(theme.surfaceDeep.r, theme.surfaceDeep.g, theme.surfaceDeep.b, 0.98)
    property bool deckExpanded: consoleConfig.deckOpen
    readonly property real deckWidth: Math.round(Math.max(520, Math.min(640, width * 0.32)))

    function fmt(n) { return Number(n).toLocaleString(Qt.locale("en_US"), "f", 0) }
    function tinted(c, a) { return Qt.rgba(c.r, c.g, c.b, a) }
    function refocus() { term.focusTerminal() }

    onActiveChanged: if (active) refocus()

    // =====================================================================
    // Reusable inline components
    // =====================================================================

    component Pill: Rectangle {
        id: pill
        property string label: ""
        property color tint: theme.accent
        property bool active: false
        property bool emphasized: false
        signal tapped()
        height: 19
        radius: height / 2
        width: pillText.implicitWidth + 16
        color: pillArea.pressed ? root.tinted(tint, 0.32)
             : active ? root.tinted(tint, 0.20)
             : emphasized ? root.tinted(tint, 0.12) : Qt.rgba(1, 1, 1, 0.05)
        border.width: 1
        border.color: active || emphasized ? root.tinted(tint, 0.55) : Qt.rgba(1, 1, 1, 0.09)
        Behavior on color { ColorAnimation { duration: 120 } }
        Text {
            id: pillText
            anchors.centerIn: parent
            text: pill.label
            font.family: root.mono
            font.pixelSize: 11
            color: pill.active || pill.emphasized ? theme.brightForeground : theme.foreground
        }
        MouseArea {
            id: pillArea
            anchors.fill: parent
            anchors.margins: -4          // 27 px touch target inside a 26 px strip
            onClicked: { pill.tapped(); root.refocus() }
        }
    }

    component TapButton: Rectangle {
        id: btn
        property string label: ""
        property string sub: ""
        property string glyph: ""
        property color tint: theme.accent
        property bool active: false
        property real labelSize: 12
        signal tapped()
        radius: 10
        clip: true
        color: btnArea.pressed ? Qt.rgba(1, 1, 1, 0.11)
             : active ? root.tinted(tint, 0.20) : Qt.rgba(1, 1, 1, 0.045)
        border.width: 1
        border.color: active ? root.tinted(tint, 0.70) : Qt.rgba(1, 1, 1, 0.08)
        scale: btnArea.pressed ? 0.965 : 1.0
        Behavior on color { ColorAnimation { duration: 140 } }
        Behavior on scale { NumberAnimation { duration: 110; easing.type: Easing.OutCubic } }

        Rectangle {
            id: ripple
            property real cx: 0
            property real cy: 0
            width: 0
            height: width
            radius: width / 2
            x: cx - width / 2
            y: cy - height / 2
            opacity: 0
            color: root.tinted(btn.tint, 0.35)
        }
        ParallelAnimation {
            id: rippleAnim
            NumberAnimation { target: ripple; property: "width"; from: 0; to: Math.max(btn.width, btn.height) * 2.4; duration: 460; easing.type: Easing.OutCubic }
            NumberAnimation { target: ripple; property: "opacity"; from: 0.85; to: 0; duration: 560; easing.type: Easing.OutQuad }
        }

        Row {
            anchors.centerIn: parent
            spacing: 7
            Text {
                visible: btn.glyph.length > 0
                anchors.verticalCenter: parent.verticalCenter
                text: btn.glyph
                font.family: root.mono
                font.pixelSize: btn.labelSize + 3
                color: btn.active ? btn.tint : root.tinted(btn.tint, 0.85)
            }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                spacing: 1
                Text {
                    text: btn.label
                    font.family: root.mono
                    font.pixelSize: btn.labelSize
                    font.weight: btn.active ? Font.DemiBold : Font.Normal
                    color: btn.active ? theme.brightForeground : theme.foreground
                }
                Text {
                    visible: btn.sub.length > 0
                    text: btn.sub
                    font.family: root.mono
                    font.pixelSize: 10
                    color: theme.dimForeground
                }
            }
        }
        MouseArea {
            id: btnArea
            anchors.fill: parent
            onPressed: (mouse) => { ripple.cx = mouse.x; ripple.cy = mouse.y; rippleAnim.restart() }
            onClicked: btn.tapped()
        }
    }

    component TouchSlider: Item {
        id: slider
        property real value: 50
        property real from: 1
        property real to: 100
        property color tint: theme.accent
        signal moved(int value)
        readonly property bool dragging: sliderArea.pressed
        property real shownFrac: Math.max(0, Math.min(1, (value - from) / (to - from)))
        implicitHeight: 30
        Behavior on shownFrac { enabled: !slider.dragging; NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }

        Rectangle {
            id: track
            anchors.verticalCenter: parent.verticalCenter
            x: 11
            width: parent.width - 22
            height: 8
            radius: 4
            color: Qt.rgba(1, 1, 1, 0.07)
            Rectangle {
                width: Math.max(track.height, track.width * slider.shownFrac)
                height: parent.height
                radius: parent.radius
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0.0; color: root.tinted(slider.tint, 0.35) }
                    GradientStop { position: 1.0; color: slider.tint }
                }
            }
        }
        Rectangle {
            id: halo
            width: 40
            height: 40
            radius: 20
            anchors.verticalCenter: parent.verticalCenter
            x: track.x + track.width * slider.shownFrac - width / 2
            color: root.tinted(slider.tint, 0.22)
            opacity: slider.dragging ? 1 : 0
            scale: slider.dragging ? 1 : 0.4
            Behavior on opacity { NumberAnimation { duration: 160 } }
            Behavior on scale { NumberAnimation { duration: 200; easing.type: Easing.OutBack } }
        }
        Rectangle {
            width: 22
            height: 22
            radius: 11
            anchors.verticalCenter: parent.verticalCenter
            x: track.x + track.width * slider.shownFrac - width / 2
            color: theme.brightForeground
            border.width: 3
            border.color: slider.tint
            scale: slider.dragging ? 1.15 : 1.0
            Behavior on scale { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
        }
        MouseArea {
            id: sliderArea
            anchors.fill: parent
            anchors.topMargin: -9
            anchors.bottomMargin: -9
            preventStealing: true
            function apply(mx) {
                const f = Math.max(0, Math.min(1, (mx - track.x) / track.width))
                const v = Math.round(slider.from + f * (slider.to - slider.from))
                if (v !== Math.round(slider.value)) slider.moved(v)
            }
            onPressed: (mouse) => apply(mouse.x)
            onPositionChanged: (mouse) => apply(mouse.x)
        }
    }

    component Card: Rectangle {
        id: card
        property string heading: ""
        property string glyph: ""
        property string trailing: ""
        property color trailingTint: theme.dimForeground
        default property alias content: cardBody.data
        radius: 14
        color: root.tinted(theme.surface, 0.50)
        border.width: 1
        border.color: root.tinted(theme.accent, 0.11)
        Rectangle {   // top sheen
            anchors { left: parent.left; right: parent.right; top: parent.top; margins: 1 }
            height: parent.height * 0.5
            radius: parent.radius
            gradient: Gradient {
                GradientStop { position: 0.0; color: Qt.rgba(1, 1, 1, 0.035) }
                GradientStop { position: 1.0; color: Qt.rgba(1, 1, 1, 0.0) }
            }
        }
        Text {
            id: cardHead
            x: 12
            y: 7
            text: (card.glyph.length > 0 ? card.glyph + "  " : "") + card.heading
            font.family: root.mono
            font.pixelSize: 10
            font.letterSpacing: 1.5
            font.weight: Font.DemiBold
            color: theme.accent
        }
        Text {
            anchors { right: parent.right; rightMargin: 12; verticalCenter: cardHead.verticalCenter }
            text: card.trailing
            font.family: root.mono
            font.pixelSize: 10
            color: card.trailingTint
        }
        Item {
            id: cardBody
            anchors { left: parent.left; right: parent.right; top: cardHead.bottom; bottom: parent.bottom
                      leftMargin: 10; rightMargin: 10; topMargin: 6; bottomMargin: 9 }
        }
    }

    component Chip: Rectangle {
        id: chip
        property string glyph: ""
        property string value: ""
        property string caption: ""
        property color tint: theme.accent
        height: 22
        radius: 6
        width: chipRow.implicitWidth + 14
        color: root.tinted(tint, 0.09)
        border.width: 1
        border.color: root.tinted(tint, 0.25)
        Row {
            id: chipRow
            anchors.centerIn: parent
            spacing: 5
            Text { text: chip.glyph; font.family: root.mono; font.pixelSize: 11; color: chip.tint; anchors.verticalCenter: parent.verticalCenter }
            Text { text: chip.value; font.family: root.mono; font.pixelSize: 11; font.weight: Font.DemiBold; color: theme.brightForeground; anchors.verticalCenter: parent.verticalCenter }
            Text { text: chip.caption; font.family: root.mono; font.pixelSize: 10; color: theme.dimForeground; anchors.verticalCenter: parent.verticalCenter }
        }
    }

    // =====================================================================
    // Layout
    // =====================================================================

    Rectangle {
        anchors.fill: parent
        color: root.obsidian
    }

    // ---------------- Terminal pane ----------------
    Item {
        id: termPane
        anchors { left: parent.left; top: parent.top; bottom: parent.bottom; right: deckPane.left }

        Rectangle {
            id: strip
            anchors { left: parent.left; right: parent.right; top: parent.top }
            height: 26
            color: root.tinted(theme.surfaceDeep, 0.98)
            Rectangle {   // accent hairline
                anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
                height: 1
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0.0; color: root.tinted(theme.accent, 0.55) }
                    GradientStop { position: 0.45; color: root.tinted(theme.accent, 0.10) }
                    GradientStop { position: 1.0; color: root.tinted(theme.magenta, 0.25) }
                }
            }

            Row {
                id: brand
                anchors { left: parent.left; leftMargin: 10; verticalCenter: parent.verticalCenter }
                spacing: 8
                Rectangle {
                    width: 7; height: 7; radius: 3.5
                    anchors.verticalCenter: parent.verticalCenter
                    color: term.running ? theme.green : theme.red
                    SequentialAnimation on opacity {
                        running: term.running
                        loops: Animation.Infinite
                        NumberAnimation { to: 0.35; duration: 1400; easing.type: Easing.InOutSine }
                        NumberAnimation { to: 1.0; duration: 1400; easing.type: Easing.InOutSine }
                    }
                }
                Text {
                    text: "ALETHEION CONSOLE"
                    font.family: root.mono
                    font.pixelSize: 11
                    font.letterSpacing: 2.2
                    font.weight: Font.DemiBold
                    color: theme.accent
                    anchors.verticalCenter: parent.verticalCenter
                }
                Text {
                    text: term.columns + "×" + term.rows
                    visible: strip.width >= 560
                    font.family: root.mono
                    font.pixelSize: 10
                    color: theme.dimForeground
                    anchors.verticalCenter: parent.verticalCenter
                }
            }

            Text {
                anchors { left: brand.right; leftMargin: 14; right: controls.left; rightMargin: 14; verticalCenter: parent.verticalCenter }
                visible: controls.left - brand.right > 48
                text: term.title
                elide: Text.ElideMiddle
                font.family: root.mono
                font.pixelSize: 10
                color: theme.dimForeground
            }

            Row {
                id: controls
                anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
                spacing: 6

                Pill { label: "A−"; visible: strip.width >= 620; onTapped: term.zoomOut() }
                Text {
                    width: 46
                    visible: strip.width >= 620
                    horizontalAlignment: Text.AlignHCenter
                    anchors.verticalCenter: parent.verticalCenter
                    text: term.fontSize.toFixed(1) + "pt"
                    font.family: root.mono
                    font.pixelSize: 11
                    color: theme.brightForeground
                    MouseArea { anchors.fill: parent; anchors.margins: -4; onClicked: { term.resetZoom(); root.refocus() } }
                }
                Pill { label: "A+"; visible: strip.width >= 620; onTapped: term.zoomIn() }

                Item { width: 4; height: 1 }

                Pill {
                    label: term.scrollOffset > 0
                           ? "↑ " + root.fmt(term.scrollOffset) + " / " + root.fmt(term.scrollbackLines)
                           : "⇵ " + root.fmt(term.scrollbackLines)
                    visible: strip.width >= 700
                    tint: theme.yellow
                    emphasized: term.scrollOffset > 0
                    onTapped: term.scrollToBottom()
                }

                Item { width: 4; height: 1 }

                Pill { label: "Paste"; onTapped: term.pasteClipboard() }
                Pill { label: "Clear"; onTapped: term.clearTerminal() }
                Pill { label: "⇧⏎"; tint: theme.magenta; emphasized: true; onTapped: term.sendShiftEnter() }

                Item { width: 4; height: 1 }

                Pill {
                    label: root.deckExpanded ? "Deck ▸" : "◂ Deck"
                    active: root.deckExpanded
                    onTapped: root.deckExpanded = !root.deckExpanded
                }
            }
        }

        Terminal {
            id: term
            anchors { left: parent.left; right: parent.right; top: strip.bottom; bottom: parent.bottom }
            colorScheme: theme
            command: consoleConfig.command
            workingDirectory: consoleConfig.workingDirectory
            autoStart: consoleConfig.autoStart
            fontSize: consoleConfig.fontSize
            backgroundOpacity: 0.98
            focus: true
            Component.onCompleted: forceActiveFocus()
        }

        // Scrollback position rail
        Rectangle {
            id: rail
            readonly property real total: term.scrollbackLines + term.rows
            visible: term.scrollbackLines > 0
            opacity: term.scrollOffset > 0 ? 0.9 : 0.0
            Behavior on opacity { NumberAnimation { duration: 260 } }
            anchors { right: term.right; rightMargin: 2 }
            width: 3
            radius: 1.5
            color: theme.accent
            height: Math.max(24, term.height * term.rows / Math.max(1, total))
            y: term.y + (term.height - height) * (1 - term.scrollOffset / Math.max(1, term.scrollbackLines))
        }

        // Jump-to-live chip
        Rectangle {
            anchors { right: term.right; bottom: term.bottom; margins: 12 }
            width: liveText.implicitWidth + 22
            height: 28
            radius: 14
            visible: opacity > 0
            opacity: term.scrollOffset > 0 ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: 200 } }
            color: root.tinted(theme.surface, 0.92)
            border.width: 1
            border.color: root.tinted(theme.accent, 0.6)
            Text {
                id: liveText
                anchors.centerIn: parent
                text: "↓ Live"
                font.family: root.mono
                font.pixelSize: 11
                color: theme.accent
            }
            MouseArea { anchors.fill: parent; anchors.margins: -6; onClicked: { term.scrollToBottom(); root.refocus() } }
        }
    }

    // ---------------- Touch command deck ----------------
    Item {
        id: deckPane
        anchors { right: parent.right; top: parent.top; bottom: parent.bottom }
        width: root.deckExpanded ? root.deckWidth : 0
        clip: true
        Behavior on width { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }

        Rectangle {
            anchors { left: parent.left; top: parent.top; bottom: parent.bottom }
            width: 1
            color: root.tinted(theme.accent, 0.16)
        }

        Item {
            id: deckContent
            width: root.deckWidth
            anchors { top: parent.top; bottom: parent.bottom; left: parent.left }
            opacity: root.deckExpanded ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: 200 } }

            Column {
                anchors { fill: parent; margins: 8; leftMargin: 9 }
                spacing: 7

                // ---- 1. Dual hardware brightness ----
                Card {
                    id: brightnessCard
                    width: parent.width
                    height: 150
                    heading: "BRIGHTNESS"
                    glyph: ""
                    trailing: deck.dryRun ? "dry-run" : "brightnessctl"

                    Column {
                        anchors.fill: parent
                        spacing: 4

                        RowLayout {
                            width: parent.width
                            spacing: 8
                            Text {
                                Layout.preferredWidth: 104
                                text: "ScreenPad · DP-3"
                                font.family: root.mono; font.pixelSize: 11
                                color: deck.padBacklightPresent || deck.dryRun ? theme.foreground : theme.dimForeground
                            }
                            TouchSlider {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 30
                                value: deck.padBrightness
                                tint: theme.accent
                                onMoved: (v) => deck.setPadBrightness(v)
                            }
                            Text {
                                Layout.preferredWidth: 40
                                horizontalAlignment: Text.AlignRight
                                text: deck.padBrightness + "%"
                                font.family: root.mono; font.pixelSize: 12; font.weight: Font.DemiBold
                                color: theme.brightForeground
                            }
                        }
                        Row {
                            spacing: 6
                            leftPadding: 112
                            Repeater {
                                model: [15, 35, 60, 90]
                                delegate: TapButton {
                                    required property int modelData
                                    width: 62; height: 26; radius: 8
                                    label: modelData + "%"
                                    labelSize: 11
                                    active: deck.padBrightness === modelData
                                    onTapped: deck.setPadBrightness(modelData)
                                }
                            }
                        }

                        RowLayout {
                            width: parent.width
                            spacing: 8
                            Text {
                                Layout.preferredWidth: 104
                                text: "OLED · eDP-1"
                                font.family: root.mono; font.pixelSize: 11
                                color: deck.oledBacklightPresent || deck.dryRun ? theme.foreground : theme.dimForeground
                            }
                            TouchSlider {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 30
                                from: 5
                                value: deck.oledBrightness
                                tint: theme.yellow
                                onMoved: (v) => deck.setOledBrightness(v)
                            }
                            Text {
                                Layout.preferredWidth: 40
                                horizontalAlignment: Text.AlignRight
                                text: deck.oledBrightness + "%"
                                font.family: root.mono; font.pixelSize: 12; font.weight: Font.DemiBold
                                color: theme.brightForeground
                            }
                        }
                        Row {
                            spacing: 6
                            leftPadding: 112
                            TapButton {
                                width: 126; height: 26; radius: 8
                                glyph: ""; label: "Pin On"; labelSize: 11
                                tint: theme.green
                                onTapped: deck.pinOn()
                            }
                            TapButton {
                                id: sleepBtn
                                property bool armed: false
                                width: 136; height: 26; radius: 8
                                glyph: ""
                                label: armed ? "Tap to confirm" : "Sleep Pad"
                                labelSize: 11
                                tint: theme.red
                                active: armed
                                onTapped: {
                                    if (armed) { armed = false; deck.sleepPad() }
                                    else { armed = true; disarm.restart() }
                                }
                                Timer { id: disarm; interval: 3000; onTriggered: sleepBtn.armed = false }
                            }
                        }
                    }
                }

                // ---- 2. cockpit-stage remote ----
                Card {
                    width: parent.width
                    height: 112
                    heading: "STAGE REMOTE · eDP-1"
                    glyph: ""
                    trailing: deck.stageLatencyUs > 0
                              ? (deck.stageOnline ? "● live " : "○ offline ") + deck.stageLatencyUs.toFixed(1) + " µs"
                              : "mmap + doorbell"
                    trailingTint: deck.stageLatencyUs > 0 ? (deck.stageOnline ? theme.green : theme.orange) : theme.dimForeground

                    Column {
                        anchors.fill: parent
                        spacing: 6
                        Row {
                            id: scenes
                            spacing: 5
                            readonly property var names: ["V120/V720", "ADE CI", "Steklov", "Kähler", "Discovery"]
                            Repeater {
                                model: 5
                                delegate: TapButton {
                                    required property int index
                                    width: (scenes.parent.width - 4 * 5) / 5
                                    height: 38
                                    label: (index + 1) + " " + scenes.names[index]
                                    labelSize: 10.5
                                    active: deck.activePill === index + 1
                                    tint: index === 4 ? theme.magenta : theme.accent
                                    onTapped: deck.selectScene(index + 1)
                                }
                            }
                        }
                        RowLayout {
                            width: parent.width
                            spacing: 5
                            TapButton {
                                Layout.preferredWidth: 92; Layout.preferredHeight: 30
                                label: "Mode A"; labelSize: 11
                                active: deck.layoutMode === "A"
                                onTapped: deck.setLayoutMode("A")
                            }
                            TapButton {
                                Layout.preferredWidth: 92; Layout.preferredHeight: 30
                                label: "Mode B"; labelSize: 11
                                active: deck.layoutMode === "B"
                                onTapped: deck.setLayoutMode("B")
                            }
                            TapButton {
                                Layout.preferredWidth: 78; Layout.preferredHeight: 30
                                glyph: ""; label: "Flip"; labelSize: 11
                                tint: theme.magenta
                                onTapped: deck.flipLayout()
                            }
                            Text {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignRight
                                elide: Text.ElideLeft
                                text: deck.stageLabel
                                font.family: root.mono; font.pixelSize: 10
                                color: theme.dimForeground
                            }
                        }
                    }
                }

                // ---- 3. Voice ----
                Card {
                    width: parent.width
                    height: 92
                    heading: "VOICE"
                    glyph: ""
                    trailing: deck.voiceStatus
                    trailingTint: deck.dictating ? theme.red : theme.dimForeground

                    RowLayout {
                        anchors.fill: parent
                        spacing: 6
                        TapButton {
                            id: dictate
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            glyph: ""
                            label: deck.dictating ? "Stop Dictation" : "Superwhisper Dictate"
                            sub: deck.dictating ? "listening…" : "Ctrl+Alt+Space"
                            labelSize: 13
                            tint: deck.dictating ? theme.red : theme.accent
                            active: deck.dictating
                            onTapped: deck.toggleDictation()
                            Rectangle {   // live recording pulse
                                anchors.fill: parent
                                radius: parent.radius
                                color: "transparent"
                                border.width: 2
                                border.color: theme.red
                                visible: deck.dictating
                                SequentialAnimation on opacity {
                                    running: deck.dictating
                                    loops: Animation.Infinite
                                    NumberAnimation { from: 1.0; to: 0.15; duration: 700; easing.type: Easing.InOutSine }
                                    NumberAnimation { from: 0.15; to: 1.0; duration: 700; easing.type: Easing.InOutSine }
                                }
                            }
                        }
                        TapButton {
                            Layout.preferredWidth: 196
                            Layout.fillHeight: true
                            glyph: ""
                            label: "Inject → Terminal"
                            sub: "single line · never auto-runs"
                            labelSize: 11.5
                            tint: theme.green
                            onTapped: deck.injectVoice()
                        }
                    }
                }

                // ---- 4. Swarm & Ground0 ----
                Card {
                    width: parent.width
                    height: Math.max(72, parent.height - y)
                    heading: "SWARM · GROUND0"
                    glyph: ""
                    trailing: status.updatedAt.length > 0 ? "5 s · " + status.updatedAt : "paused"

                    Column {
                        anchors.fill: parent
                        spacing: 6
                        Flow {
                            width: parent.width
                            spacing: 5
                            Chip { glyph: "∑"; value: status.theorems > 0 ? root.fmt(status.theorems) : "…"; caption: "thm"; tint: theme.green }
                            Chip { glyph: "◇"; value: String(status.ground0Entries); caption: "G0 · " + status.ground0N1 + " N1"; tint: theme.accent }
                            Chip { glyph: "⚙"; value: status.swarmWorking + "/" + status.swarmWorkers; caption: "swarm"; tint: theme.magenta }
                            Chip { glyph: "›_"; value: status.radarBreakdown.length > 0 ? String(status.radarTasks) : String(status.cliTasks); caption: "CLI"; tint: theme.yellow }
                        }
                        Text {
                            width: parent.width
                            elide: Text.ElideRight
                            text: status.radarBreakdown.length > 0 ? status.radarBreakdown
                                  : (status.cliBreakdown.length > 0 ? status.cliBreakdown : "no external CLI tasks")
                            font.family: root.mono; font.pixelSize: 10
                            color: theme.dimForeground
                        }
                    }
                }
            }
        }
    }

    // ---------------- Toast ----------------
    Rectangle {
        id: toast
        property string kind: "info"
        anchors { horizontalCenter: termPane.horizontalCenter; bottom: parent.bottom; bottomMargin: 18 }
        width: Math.min(termPane.width - 40, toastText.implicitWidth + 30)
        height: 32
        radius: 16
        opacity: 0
        visible: opacity > 0
        color: root.tinted(theme.surface, 0.96)
        border.width: 1
        border.color: kind === "error" ? theme.red : (kind === "ok" ? theme.green : theme.accent)
        Text {
            id: toastText
            anchors.centerIn: parent
            width: Math.min(implicitWidth, toast.width - 30)
            elide: Text.ElideRight
            font.family: root.mono
            font.pixelSize: 11
            color: theme.brightForeground
        }
        SequentialAnimation {
            id: toastAnim
            NumberAnimation { target: toast; property: "opacity"; to: 1; duration: 160 }
            PauseAnimation { duration: 2600 }
            NumberAnimation { target: toast; property: "opacity"; to: 0; duration: 360 }
        }
    }

    Connections {
        target: deck
        function onNotice(text, kind) {
            toastText.text = text
            toast.kind = kind
            toastAnim.restart()
        }
        function onVoiceText(text) {
            term.pasteText(text)
            root.refocus()
        }
    }

    Binding {
        target: status
        property: "active"
        value: root.deckExpanded && root.visible
    }
}
