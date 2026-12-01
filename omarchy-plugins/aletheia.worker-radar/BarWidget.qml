import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui

BarWidget {
  id: root
  moduleName: "aletheia.worker-radar"

  property int total: 0
  property string statusClass: "idle"
  property string barText: "◈ 0"
  property string radarTooltip: ""

  readonly property string homeDir: Quickshell.env("HOME") || ""
  readonly property string radarBin: homeDir + "/.local/bin/aletheion-worker-radar"
  readonly property string hudBin: homeDir + "/.local/bin/aletheion-worker-hud"

  Commons.Translations {
    id: strings
    directory: Qt.resolvedUrl("i18n")
  }

  // Radar output is untrusted command text: never let markup reach a Text sink.
  function sanitizePlainText(raw) {
    return String(raw || "").replace(/[<>]/g, "")
  }

  function applyPayload(text) {
    var payload = null
    try { payload = JSON.parse(text) } catch (err) { return }
    if (!payload || typeof payload.text !== "string") return
    root.barText = payload.text
    root.radarTooltip = root.sanitizePlainText(payload.tooltip)
    root.statusClass = String(payload["class"] || "idle")
    root.total = Number(payload.total) || 0
  }

  function refresh() {
    if (!pollProc.running) pollProc.running = true
  }

  Timer {
    interval: 2000
    repeat: true
    running: true
    triggeredOnStart: true
    onTriggered: root.refresh()
  }

  Process {
    id: pollProc
    command: [root.radarBin, "--waybar"]
    stdout: StdioCollector {
      waitForEnd: true
      onStreamFinished: root.applyPayload(text)
    }
  }

  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  BarIconButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    // U+25C8 white diamond containing black small diamond — radar blip.
    text: "◈"
    labelText: root.total > 0 ? String(root.total) : ""
    slotSize: Style.bar.statusSlot
    active: root.total > 0
    useActiveColor: true
    activeColor: (root.statusClass === "claude-active" || root.statusClass === "gpu-active")
                 ? Commons.Color.urgent : Commons.Color.foreground
    foreground: root.total > 0 ? (bar ? bar.barForeground : Commons.Color.foreground) : Commons.Color.muted
    tooltipText: root.radarTooltip.length > 0 ? root.radarTooltip : strings.t("tooltip.pending")

    onPressed: function(b) {
      if (!root.bar) return
      if (b === Qt.RightButton) root.refresh()
      else root.bar.run(root.hudBin)
    }
  }
}
