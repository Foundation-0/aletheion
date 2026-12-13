import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Aletheion.Stage 1.0

ApplicationWindow {
    id: win
    visible: true
    width: 1440
    height: 820
    minimumWidth: 720
    minimumHeight: 420
    title: qsTr("Aletheion Cockpit Stage")
    color: theme.background

    Material.theme: Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground
    Material.roundedScale: theme.radius

    // NOTE: inside StageGlItem `backend` resolves to the item's own property, so the
    // context object is re-exported here under a distinct name for that binding.
    readonly property QtObject cockpitBackend: backend
    readonly property bool compactPad: height <= 600 || backend.layoutMode === "B"
    readonly property bool narrow: width < 1280
    property bool showShortcuts: false

    // Keyboard-first shortcuts (Omarchy App standard)
    Shortcut { sequences: ["Q", "Ctrl+Q"]; context: Qt.ApplicationShortcut; onActivated: Qt.quit() }
    Shortcut { sequence: "?"; context: Qt.ApplicationShortcut; onActivated: win.showShortcuts = !win.showShortcuts }
    Shortcut { sequence: "1"; context: Qt.ApplicationShortcut; onActivated: backend.setActiveScene(0) }
    Shortcut { sequence: "2"; context: Qt.ApplicationShortcut; onActivated: backend.setActiveScene(1) }
    Shortcut { sequence: "3"; context: Qt.ApplicationShortcut; onActivated: backend.setActiveScene(2) }
    Shortcut { sequence: "4"; context: Qt.ApplicationShortcut; onActivated: backend.setActiveScene(3) }
    Shortcut { sequence: "A"; context: Qt.ApplicationShortcut; onActivated: backend.switchLayoutMode("A", false) }
    Shortcut { sequence: "B"; context: Qt.ApplicationShortcut; onActivated: backend.switchLayoutMode("B", false) }
    Shortcut { sequence: "Space"; context: Qt.ApplicationShortcut; onActivated: glStage.autoOrbit = !glStage.autoOrbit }
    Shortcut { sequence: "R"; context: Qt.ApplicationShortcut; onActivated: backend.refreshLiveReceipts() }
    Shortcut { sequence: "V"; context: Qt.ApplicationShortcut; onActivated: backend.triggerSuperwhisperToggle() }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: compactPad ? 6 : 10
        spacing: compactPad ? 6 : 8

        // Top Bar: Scene Pills + Live Dual-Screen Mode Flip + Native RSS/IPC Telemetry
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: compactPad ? 48 : 54
            color: theme.surface
            radius: theme.radius
            border.color: theme.border
            border.width: 1

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                spacing: 6

                Label {
                    visible: !win.narrow
                    text: "ALETHEION STAGE"
                    color: theme.accent
                    font.bold: true
                    font.pixelSize: compactPad ? 13 : 15
                    font.letterSpacing: 1.1
                }

                Repeater {
                    model: [
                        { id: 0, label: qsTr("1: V120/ADE"), short: "1 V120" },
                        { id: 1, label: qsTr("2: Steklov"), short: "2 Stek" },
                        { id: 2, label: qsTr("3: Kahler"), short: "3 Kahl" },
                        { id: 3, label: qsTr("4: Discovery"), short: "4 DSC" }
                    ]
                    Button {
                        text: win.narrow ? modelData.short : modelData.label
                        leftPadding: 8; rightPadding: 8
                        highlighted: backend.activeScene === modelData.id
                        onClicked: backend.setActiveScene(modelData.id)
                        implicitHeight: compactPad ? 38 : 42
                        font.pixelSize: 12
                    }
                }

                Item { Layout.fillWidth: true }

                Label {
                    visible: !compactPad && win.width >= 1100
                    text: backend.ipcSummary + " | RSS " + backend.rssMiB.toFixed(1) + " MiB"
                    color: theme.muted
                    font.pixelSize: 11
                    font.family: "monospace"
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                    Layout.maximumWidth: implicitWidth
                    Layout.minimumWidth: 0
                }

                Button {
                    text: win.narrow ? qsTr("Mode A").replace("Mode ", "").replace("Live ", "") : qsTr("Mode A")
                    leftPadding: 8; rightPadding: 8
                    highlighted: backend.layoutMode === "A"
                    onClicked: backend.switchLayoutMode("A", false)
                    implicitHeight: compactPad ? 38 : 42
                    font.pixelSize: 11
                }
                Button {
                    text: win.narrow ? qsTr("Mode B").replace("Mode ", "").replace("Live ", "") : qsTr("Mode B")
                    leftPadding: 8; rightPadding: 8
                    highlighted: backend.layoutMode === "B"
                    onClicked: backend.switchLayoutMode("B", false)
                    implicitHeight: compactPad ? 38 : 42
                    font.pixelSize: 11
                }
                Button {
                    text: win.narrow ? qsTr("Live Flip").replace("Mode ", "").replace("Live ", "") : qsTr("Live Flip")
                    leftPadding: 8; rightPadding: 8
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Execute Mode A/B via direct Hyprland AF_UNIX socket (0 edits to ~/.config/hypr)")
                    onClicked: backend.switchLayoutMode(backend.layoutMode === "A" ? "B" : "A", true)
                    implicitHeight: compactPad ? 38 : 42
                    font.pixelSize: 11
                }
            }
        }

        // Main Split Stage: Bare-Metal OpenGL 4.6 Canvas + Interactive Math/Epistemic/Hot-QML Inspector
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: compactPad ? 6 : 10

            // CHANNEL A: Bare-Metal OpenGL 4.6 GPU Viewport (zero-copy mmap VBO + hot GLSL)
            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: compactPad ? 540 : 580
                Layout.minimumWidth: 300
                color: "#0a1020"
                radius: theme.radius
                border.color: theme.border
                border.width: 1
                clip: true

                StageGlItem {
                    id: glStage
                    anchors.fill: parent
                    objectName: "stageGl"
                    backend: win.cockpitBackend
                    accentColor: theme.accent
                    backgroundColor: "#0a1020"
                }

                // Native libinput Multi-Touch / Stylus Orbit & Pinch Handlers
                DragHandler {
                    target: null
                    property point lastPos: Qt.point(0, 0)
                    onActiveChanged: if (active) lastPos = centroid.position
                    onCentroidChanged: {
                        if (!active) return
                        const dx = centroid.position.x - lastPos.x
                        const dy = centroid.position.y - lastPos.y
                        lastPos = centroid.position
                        glStage.orbitDelta(dx, dy)
                    }
                }
                PinchHandler {
                    target: null
                    property real lastScale: 1.0
                    onActiveChanged: if (active) lastScale = 1.0
                    onActiveScaleChanged: {
                        if (!active || lastScale <= 0) return
                        glStage.pinchScale(activeScale / lastScale)
                        lastScale = activeScale
                    }
                }
                TapHandler {
                    onDoubleTapped: glStage.resetCamera()
                }
                WheelHandler {
                    onWheel: function(ev) {
                        glStage.pinchScale(ev.angleDelta.y > 0 ? 1.08 : 0.92)
                    }
                }

                // Top-left live HUD overlay
                Rectangle {
                    anchors.top: parent.top
                    anchors.left: parent.left
                    anchors.margins: 10
                    color: Qt.rgba(0.05, 0.06, 0.09, 0.84)
                    radius: Math.min(4, theme.radius)
                    border.color: theme.border
                    border.width: 1
                    implicitWidth: Math.min(parent.width - 20, hudCol.implicitWidth + 20)
                    implicitHeight: hudCol.implicitHeight + 14

                    ColumnLayout {
                        id: hudCol
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 2
                        Label {
                            text: backend.stageTitle
                            color: theme.foreground
                            font.bold: true
                            font.pixelSize: compactPad ? 12 : 14
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                        Label {
                            text: backend.stageSubtitle
                            color: theme.accent
                            font.pixelSize: 11
                            font.family: "monospace"
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                        Label {
                            visible: backend.calloutText.length > 0
                            text: ">> " + backend.calloutText
                            color: "#52e5a8"
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }
                }

                // Bottom-left GPU + 4D rotation touch strip
                Rectangle {
                    anchors.bottom: parent.bottom
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.margins: 8
                    color: Qt.rgba(0.05, 0.06, 0.09, 0.84)
                    radius: Math.min(4, theme.radius)
                    border.color: theme.border
                    border.width: 1
                    height: 44

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 8

                        Button {
                            text: glStage.autoOrbit ? qsTr("Pause") : qsTr("Orbit")
                            onClicked: glStage.autoOrbit = !glStage.autoOrbit
                            implicitHeight: 34
                            font.pixelSize: 11
                        }
                        Label { text: "XW"; color: theme.muted; font.pixelSize: 11 }
                        Slider {
                            from: -3.14; to: 3.14; value: glStage.rotXW
                            onMoved: glStage.rotXW = value
                            Layout.preferredWidth: compactPad || win.narrow ? 70 : 110
                            Layout.minimumWidth: 50
                        }
                        Label { text: "YW"; color: theme.muted; font.pixelSize: 11 }
                        Slider {
                            from: -3.14; to: 3.14; value: glStage.rotYW
                            onMoved: glStage.rotYW = value
                            Layout.preferredWidth: compactPad || win.narrow ? 70 : 110
                            Layout.minimumWidth: 50
                        }
                        Label {
                            text: glStage.vertexCount + "V / " + glStage.edgeCount + "E | " + glStage.shaderStatus
                            color: glStage.vertexCount > 0 ? "#52e5a8" : "#ff5c6c"
                            font.pixelSize: 10
                            font.family: "monospace"
                            elide: Text.ElideRight
                            horizontalAlignment: Text.AlignRight
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                        }
                    }
                }
            }

            // CHANNEL B: Native Declarative QML Inspector + Hot-Swapped QML Fragment Slot
            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: compactPad ? 460 : 420
                Layout.minimumWidth: 280
                Layout.maximumWidth: win.width >= 1600 ? 560 : 99999
                color: theme.surface
                radius: theme.radius
                border.color: theme.border
                border.width: 1
                clip: true

                Flickable {
                    anchors.fill: parent
                    anchors.margins: 10
                    contentWidth: width
                    contentHeight: rightCol.implicitHeight
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                    ColumnLayout {
                        id: rightCol
                        width: parent.width - 8
                        spacing: 10

                        // SCENE 0 INSPECTOR: V_120/V_720 + ADE Class-I {A2,A3,D4,A7,D8,E8}
                        ColumnLayout {
                            visible: backend.activeScene === 0
                            Layout.fillWidth: true
                            spacing: 8

                            Label {
                                text: qsTr("ADE Class-I {A2, A3, D4, A7, D8, E8} & H_4 Atlas")
                                color: theme.accent
                                font.bold: true
                                font.pixelSize: 13
                                wrapMode: Text.Wrap
                                Layout.fillWidth: true
                            }

                            Flow {
                                Layout.fillWidth: true
                                spacing: 5
                                Repeater {
                                    model: backend.polytopeList
                                    Button {
                                        text: modelData.id + " (" + modelData.dichotomyClass.replace("Class ", "C") + ")"
                                        highlighted: backend.polytopeIndex === modelData.index
                                        onClicked: backend.setPolytopeIndex(modelData.index)
                                        implicitHeight: 38
                                        leftPadding: 8; rightPadding: 8
                                        font.pixelSize: 11
                                    }
                                }
                            }

                            Flow {
                                Layout.fillWidth: true
                                spacing: 4
                                Switch {
                                    text: qsTr("Covering Witness")
                                    checked: backend.showCoveringWitness
                                    onToggled: backend.setShowCoveringWitness(checked)
                                    font.pixelSize: 11
                                }
                                Switch {
                                    text: qsTr("E8 Deep/Shallow Split")
                                    checked: backend.showShallowSplit
                                    onToggled: backend.setShowShallowSplit(checked)
                                    font.pixelSize: 11
                                }
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                color: theme.surfaceElevated
                                radius: Math.min(4, theme.radius)
                                border.color: theme.border
                                border.width: 1
                                implicitHeight: polyCard.implicitHeight + 18

                                ColumnLayout {
                                    id: polyCard
                                    anchors.fill: parent
                                    anchors.margins: 9
                                    spacing: 4
                                    readonly property var p: backend.currentPolytope
                                    Label { text: polyCard.p.name + "  [" + polyCard.p.ambient + " | " + polyCard.p.vertices + "V]"; color: theme.foreground; font.bold: true; font.pixelSize: 12; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                                    Label { text: "Pack: " + polyCard.p.thetaPack; color: "#52e5a8"; font.pixelSize: 11; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                                    Label { text: "Cover: " + polyCard.p.thetaCov; color: theme.accent; font.pixelSize: 11; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                                    Label { text: "MinPoly: " + polyCard.p.minPoly; color: theme.foreground; font.family: "monospace"; font.pixelSize: 11; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                                    Label { text: "Zener: " + polyCard.p.zenerA; color: theme.muted; font.pixelSize: 11; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                                    Label { text: "Mechanism: " + polyCard.p.obstruction; color: "#ff9977"; font.pixelSize: 11; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                                    Label { text: "Lean 4.36.0: " + polyCard.p.leanTheorem; color: "#82b8ff"; font.family: "monospace"; font.pixelSize: 10; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                                }
                            }
                        }

                        // SCENE 1 INSPECTOR: Steklov-Schur Galois-Descent Morph
                        ColumnLayout {
                            id: stekCol
                            visible: backend.activeScene === 1
                            Layout.fillWidth: true
                            spacing: 8
                            readonly property var s: backend.currentSteklov

                            Label {
                                text: qsTr("Steklov-Schur Galois-Descent Morph (N -> 2/(pi^2 d^2))")
                                color: theme.accent
                                font.bold: true
                                font.pixelSize: 13
                                wrapMode: Text.Wrap
                                Layout.fillWidth: true
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                Label { text: "N = " + backend.steklovN; color: theme.foreground; font.bold: true; font.pixelSize: 14; Layout.preferredWidth: 64 }
                                Slider {
                                    from: 2; to: 64; stepSize: 2; value: backend.steklovN
                                    onMoved: backend.setSteklovN(Math.round(value))
                                    Layout.fillWidth: true
                                }
                            }

                            Flow {
                                Layout.fillWidth: true
                                spacing: 5
                                Repeater {
                                    model: [
                                        { n: 2, t: "N=2 (Q)" },
                                        { n: 4, t: "N=4 (Q)" },
                                        { n: 6, t: "N=6 (Q)" },
                                        { n: 8, t: "N=8 (sqrt2->Q)" },
                                        { n: 10, t: "N=10 (OBSTR!)" },
                                        { n: 12, t: "N=12 (MAX!)" },
                                        { n: 24, t: "N=24" },
                                        { n: 48, t: "N=48" }
                                    ]
                                    Button {
                                        text: modelData.t
                                        highlighted: backend.steklovN === modelData.n
                                        onClicked: backend.setSteklovN(modelData.n)
                                        implicitHeight: 38
                                        leftPadding: 8; rightPadding: 8
                                        font.pixelSize: 11
                                    }
                                }
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                color: theme.surfaceElevated
                                radius: Math.min(4, theme.radius)
                                border.color: stekCol.s.galoisClass === "OBSTRUCTION" ? "#ff4d5a" : (stekCol.s.isStrictDescent ? theme.accent : theme.border)
                                border.width: 1
                                implicitHeight: stekCard.implicitHeight + 18

                                ColumnLayout {
                                    id: stekCard
                                    anchors.fill: parent
                                    anchors.margins: 9
                                    spacing: 4
                                    Label { text: stekCol.s.galoisLabel + " [" + stekCol.s.fieldName + "]"; color: stekCol.s.galoisClass === "OBSTRUCTION" ? "#ff6b78" : theme.accent; font.bold: true; font.pixelSize: 12; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                                    Label { text: "Exact Schur diagonal s_0 = " + stekCol.s.s0 + " (M = " + stekCol.s.M + ")"; color: theme.foreground; font.family: "monospace"; font.pixelSize: 11; wrapMode: Text.WrapAnywhere; Layout.fillWidth: true }
                                    Label { text: stekCol.s.exactRowText; color: "#52e5a8"; font.family: "monospace"; font.pixelSize: 11; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                                    Label { text: "g_1(N) = " + Number(stekCol.s.g1Value).toFixed(6) + "  ->  2/pi^2 = " + Number(stekCol.s.rieszLimitD1).toFixed(6); color: theme.foreground; font.family: "monospace"; font.pixelSize: 11; wrapMode: Text.WrapAnywhere; Layout.fillWidth: true }
                                    Label { text: "Archimedes Q-envelope: " + stekCol.s.archBounds; color: "#82b8ff"; font.family: "monospace"; font.pixelSize: 11; wrapMode: Text.WrapAnywhere; Layout.fillWidth: true }
                                    Label { text: stekCol.s.obstructionNote; color: theme.muted; font.pixelSize: 11; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                                }
                            }
                        }

                        // SCENE 2 INSPECTOR: Kahler-Schur PT-Krein & F_4 Bregman
                        ColumnLayout {
                            visible: backend.activeScene === 2
                            Layout.fillWidth: true
                            spacing: 8
                            Label { text: qsTr("Kahler-Schur PT-Krein & Curved F_4 Bregman Cone"); color: theme.accent; font.bold: true; font.pixelSize: 13; wrapMode: Text.Wrap; Layout.fillWidth: true }
                            RowLayout {
                                Layout.fillWidth: true
                                Label { text: "gamma = " + backend.kahlerGamma.toFixed(2); color: theme.foreground; font.family: "monospace"; Layout.preferredWidth: 96 }
                                Slider {
                                    from: 0.15; to: 1.40; value: backend.kahlerGamma
                                    onMoved: backend.setKahlerGamma(value)
                                    Layout.fillWidth: true
                                }
                            }
                            Label {
                                text: qsTr("Gold ring marks the exact Krein exceptional boundary r = 1/gamma separating the real-spectrum PT dome (cyan) from broken complex modes (crimson).")
                                color: theme.muted; font.pixelSize: 11; wrapMode: Text.WordWrap; Layout.fillWidth: true
                            }
                        }

                        // SCENE 3 INSPECTOR: Crystal Lattice 4-Lane Discovery Hub & Slice Assignment
                        ColumnLayout {
                            visible: backend.activeScene === 3
                            Layout.fillWidth: true
                            spacing: 8

                            RowLayout {
                                Layout.fillWidth: true
                                Label {
                                    text: qsTr("Epistemic Discovery Hub (%1 Pure-Init Lean Theorems)").arg(Number(backend.totalTheorems).toLocaleString(Qt.locale("en_US"), "f", 0))
                                    color: theme.accent; font.bold: true; font.pixelSize: 12; Layout.fillWidth: true; wrapMode: Text.Wrap
                                }
                                Button { text: qsTr("Refresh"); onClicked: backend.refreshLiveReceipts(); implicitHeight: 34; font.pixelSize: 11 }
                            }

                            // 4-Lane Summary Strip
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 4
                                Repeater {
                                    model: [
                                        { k: "Exploring", v: backend.laneCounts.exploring || 0, c: "#66b2ff" },
                                        { k: "Pending", v: backend.laneCounts.pending || 0, c: "#ffd60a" },
                                        { k: "Proven", v: backend.laneCounts.proven || 0, c: "#52e5a8" },
                                        { k: "Killed", v: backend.laneCounts.killed || 0, c: "#ff5c6c" }
                                    ]
                                    Rectangle {
                                        Layout.fillWidth: true; height: 42
                                        color: theme.surfaceElevated; radius: Math.min(4, theme.radius)
                                        border.color: modelData.c; border.width: 1
                                        ColumnLayout {
                                            anchors.centerIn: parent; spacing: 0
                                            Label { text: modelData.v; color: modelData.c; font.bold: true; font.pixelSize: 14; Layout.alignment: Qt.AlignHCenter }
                                            Label { text: modelData.k; color: theme.muted; font.pixelSize: 10; Layout.alignment: Qt.AlignHCenter }
                                        }
                                    }
                                }
                            }

                            // Live discovery track cards (tap to jump into interactive GPU scene!)
                            Repeater {
                                model: backend.discoveryTracks
                                Rectangle {
                                    Layout.fillWidth: true
                                    color: theme.surfaceElevated
                                    radius: Math.min(4, theme.radius)
                                    border.color: theme.border; border.width: 1
                                    implicitHeight: cardCol.implicitHeight + 14

                                    ColumnLayout {
                                        id: cardCol
                                        anchors.fill: parent; anchors.margins: 7; spacing: 2
                                        RowLayout {
                                            Layout.fillWidth: true
                                            Label { text: modelData.id + " · " + modelData.theorems + " thms [" + modelData.tier + "]"; color: theme.accent; font.bold: true; font.pixelSize: 11; Layout.fillWidth: true; elide: Text.ElideRight; Layout.minimumWidth: 0 }
                                            Label { text: "sha:" + modelData.sha12; visible: cardCol.width > 330; color: theme.muted; font.family: "monospace"; font.pixelSize: 10 }
                                            Button {
                                                text: qsTr("3D")
                                                visible: modelData.scene !== 3
                                                onClicked: backend.setActiveScene(modelData.scene)
                                                implicitHeight: 28; implicitWidth: 44; font.pixelSize: 10
                                            }
                                        }
                                        Label {
                                            text: modelData.status
                                            color: modelData.statusCode === 0 ? "#52e5a8" : (modelData.statusCode === 1 ? "#5ad8ff" : "#b48cff")
                                            font.bold: true; font.pixelSize: 11; wrapMode: Text.Wrap; Layout.fillWidth: true
                                        }
                                        Label { text: modelData.highlight; color: theme.foreground; font.pixelSize: 11; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                                        Label { text: modelData.lane + " | " + modelData.audits; color: theme.muted; font.family: "monospace"; font.pixelSize: 10; wrapMode: Text.WrapAnywhere; Layout.fillWidth: true }
                                    }
                                }
                            }

                            // Fail-Closed Multi-Agent Slice Assignment (untrusted denylist / proof-only off ML)
                            Rectangle {
                                Layout.fillWidth: true
                                color: theme.surfaceElevated
                                radius: Math.min(4, theme.radius)
                                border.color: theme.border; border.width: 1
                                implicitHeight: assignCol.implicitHeight + 16

                                ColumnLayout {
                                    id: assignCol
                                    anchors.fill: parent; anchors.margins: 8; spacing: 6
                                    Label { text: qsTr("Assign Slice -> Telemetry Ring (Fail-Closed Guards)"); color: theme.accent; font.bold: true; font.pixelSize: 11; wrapMode: Text.Wrap; Layout.fillWidth: true }
                                    GridLayout {
                                        Layout.fillWidth: true; columnSpacing: 6; rowSpacing: 4
                                        columns: assignCol.width >= 380 ? 3 : 1
                                        ComboBox { id: sliceBox; model: ["STEKLOV-PI", "V120-PI", "PORTAL-PI", "OPTION-II", "ML-SILITRAIN"]; Layout.fillWidth: true; Layout.minimumWidth: 0; font.pixelSize: 11 }
                                        ComboBox { id: kindBox; model: ["PI_NOTE", "NEON_POD", "CLI_PEER", "MITOSIS_AB"]; Layout.fillWidth: true; Layout.minimumWidth: 0; font.pixelSize: 11 }
                                        ComboBox { id: peerBox; model: ["neon-pod", "compute-peer", "review-peer", "proof-only", "untrusted-blocked"]; Layout.fillWidth: true; Layout.minimumWidth: 0; font.pixelSize: 11 }
                                    }
                                    RowLayout {
                                        Layout.fillWidth: true; spacing: 6
                                        TextField { id: noteField; placeholderText: qsTr("Directive / note..."); Layout.fillWidth: true; implicitHeight: 38 }
                                        Button {
                                            text: qsTr("Assign")
                                            highlighted: true
                                            implicitHeight: 38
                                            onClicked: {
                                                backend.assignSlice(sliceBox.currentText, kindBox.currentText, peerBox.currentText, noteField.text)
                                                noteField.text = ""
                                            }
                                        }
                                    }
                                    Label {
                                        visible: backend.lastPolicyBanner.length > 0
                                        text: backend.lastPolicyBanner
                                        color: backend.lastPolicyBanner.startsWith("BLOCKED") ? "#ff5c6c" : "#52e5a8"
                                        font.pixelSize: 11; wrapMode: Text.WordWrap; Layout.fillWidth: true
                                    }
                                }
                            }
                        }

                        // CHANNEL B LIVE HOT-SWAPPED QML FRAGMENT LOADER (pushed via POSIX mmap + doorbell!)
                        Rectangle {
                            Layout.fillWidth: true
                            color: theme.background
                            radius: Math.min(4, theme.radius)
                            border.color: theme.border; border.width: 1
                            implicitHeight: qmlSlotCol.implicitHeight + 16

                            ColumnLayout {
                                id: qmlSlotCol
                                anchors.fill: parent; anchors.margins: 8; spacing: 6
                                Label { text: qsTr("Live Hot-Swap QML Slot (gen %1)").arg(backend.hotQmlGeneration); color: theme.muted; font.bold: true; font.pixelSize: 11; wrapMode: Text.Wrap; Layout.fillWidth: true }
                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 5
                                    Button { text: qsTr("Hot QML #1"); onClicked: backend.applyHotQmlSample(1); implicitHeight: 32; leftPadding: 8; rightPadding: 8; font.pixelSize: 10 }
                                    Button { text: qsTr("Hot QML #2"); onClicked: backend.applyHotQmlSample(2); implicitHeight: 32; leftPadding: 8; rightPadding: 8; font.pixelSize: 10 }
                                    Button { text: qsTr("Clear"); visible: backend.hotQmlSource.length > 0; onClicked: backend.clearHotQml(); implicitHeight: 32; leftPadding: 8; rightPadding: 8; font.pixelSize: 10 }
                                }
                                Label {
                                    visible: backend.hotQmlError.length > 0
                                    text: backend.hotQmlError
                                    color: "#ff5c6c"; font.pixelSize: 11; wrapMode: Text.WordWrap; Layout.fillWidth: true
                                }
                                Item {
                                    id: hotQmlHost
                                    Layout.fillWidth: true
                                    implicitHeight: childrenRect.height
                                    property var dynamicObj: null
                                    Connections {
                                        target: backend
                                        function onHotQmlChanged() {
                                            if (hotQmlHost.dynamicObj) {
                                                hotQmlHost.dynamicObj.destroy()
                                                hotQmlHost.dynamicObj = null
                                            }
                                            if (backend.hotQmlSource.length > 0) {
                                                try {
                                                    hotQmlHost.dynamicObj = Qt.createQmlObject(backend.hotQmlSource, hotQmlHost, "hotFragment")
                                                    if (hotQmlHost.dynamicObj) {
                                                        hotQmlHost.dynamicObj.width = Qt.binding(function() { return hotQmlHost.width })
                                                    }
                                                } catch (e) {
                                                    console.warn("Hot QML fragment rejected:", e)
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        // Bottom Superwhisper Voice + Dual-Screen Hardware Status Bar
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: compactPad ? 46 : 50
            color: theme.surface
            radius: theme.radius
            border.color: theme.border; border.width: 1

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10; anchors.rightMargin: 10; spacing: 8

                Button {
                    text: qsTr("Dictate (V)")
                    highlighted: true
                    onClicked: backend.triggerSuperwhisperToggle()
                    implicitHeight: 36; font.pixelSize: 11
                }
                Button {
                    text: qsTr("Pull Voice")
                    onClicked: backend.readSuperwhisperAndDispatch()
                    implicitHeight: 36; font.pixelSize: 11
                }
                TextField {
                    id: voiceInput
                    placeholderText: win.narrow ? qsTr("Voice command...") : qsTr("Voice / Superwhisper command (e.g. 'N equals 12', 'show V720', 'show E8', 'Mode B')...")
                    Layout.fillWidth: true
                    Layout.minimumWidth: 80
                    implicitHeight: 36
                    onAccepted: {
                        if (text.trim().length > 0) {
                            backend.runVoiceCommand(text)
                            text = ""
                        }
                    }
                }
                Button {
                    text: qsTr("Run")
                    onClicked: {
                        if (voiceInput.text.trim().length > 0) {
                            backend.runVoiceCommand(voiceInput.text)
                            voiceInput.text = ""
                        }
                    }
                    implicitHeight: 36; font.pixelSize: 11
                }
                Label {
                    visible: !compactPad && win.width >= 1400
                    text: backend.hardwareSummary
                    color: theme.muted; font.pixelSize: 10; font.family: "monospace"
                    elide: Text.ElideRight
                    Layout.maximumWidth: 420
                }
            }
        }
    }

    // Keyboard Shortcut Overlay (?)
    Rectangle {
        visible: win.showShortcuts
        anchors.centerIn: parent
        width: Math.min(460, win.width - 24); height: Math.min(300, win.height - 24)
        color: theme.surfaceElevated
        radius: theme.radius
        border.color: theme.accent; border.width: 2
        z: 100

        ColumnLayout {
            anchors.fill: parent; anchors.margins: 16; spacing: 6
            Label { text: qsTr("Keyboard & Touch Controls"); color: theme.accent; font.bold: true; font.pixelSize: 15 }
            Label { text: "1 / 2 / 3 / 4  —  V120+ADE / Steklov / Kahler / Discovery Hub"; color: theme.foreground; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true }
            Label { text: "A / B  —  Preview Mode A (Stage-Top) / Mode B (Stage-Pad)"; color: theme.foreground; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true }
            Label { text: "Space  —  Toggle 4D Hopf/Clifford auto-orbit"; color: theme.foreground; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true }
            Label { text: "V  —  Toggle Superwhisper dictation (Ctrl+Alt+Space)"; color: theme.foreground; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true }
            Label { text: "Touch  —  1-finger drag orbits, 2-finger pinch zooms, double-tap resets"; color: theme.foreground; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true }
            Label { text: "R / ? / Q  —  Refresh receipts / Toggle help / Quit"; color: theme.foreground; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true }
            Item { Layout.fillHeight: true }
            Button { text: qsTr("Close"); onClicked: win.showShortcuts = false; Layout.alignment: Qt.AlignRight }
        }
    }
}
