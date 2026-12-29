pragma Singleton
import QtQuick
import NativeLauncher.Backend

// Design tokens: deep blue-black surfaces with a saturated blue accent and yellow
// highlights; red, blue, yellow and green appear only as small decorations.
QtObject {
    readonly property color bg: "#05070d"
    readonly property color bgRaised: "#0a0d16"
    readonly property color sidebar: "#070a12"
    readonly property color surface: "#0f1320"
    readonly property color surfaceHigh: "#161b2b"
    readonly property color surfaceHover: "#1e2538"
    readonly property color surfaceSunken: "#0b0f19"
    readonly property color border: "#222a3f"
    readonly property color borderStrong: "#35405c"
    readonly property color accent: "#2f6bff"
    readonly property color accentMid: "#4d82ff"
    readonly property color accentBright: "#7aa3ff"
    readonly property color accentAlt: "#25c2a0"
    readonly property color accentDeep: "#163a96"
    readonly property color highlight: "#f6c218"
    readonly property color text: "#f2f5fb"
    readonly property color textMuted: "#a4adc4"
    readonly property color textFaint: "#66708a"
    readonly property color success: "#3fcf8e"
    readonly property color warning: "#f5a524"
    readonly property color danger: "#ff5f6d"
    readonly property color info: "#7fb2ff"
    // Four decoration colours (badges, stripes); never a logo.
    readonly property var deco: ["#e8332b", "#2f6bff", "#f6c218", "#1fae5b"]
    readonly property color backdropA: "#2f6bff"
    readonly property color backdropB: "#1fae5b"

    readonly property real coverAspect: 0.78  // cartridge label height / width
    readonly property int radiusSmall: 6
    readonly property int radius: 10
    readonly property int radiusLarge: 16
    readonly property int gap: 16
    readonly property int pagePadding: 32

    readonly property int captionSize: 12
    readonly property int bodySize: 14
    readonly property int subtitleSize: 16
    readonly property int titleSize: 20
    readonly property int headlineSize: 28

    readonly property bool reduceMotion: Launcher.reduceMotion
    readonly property int fast: reduceMotion ? 0 : 130
    readonly property int normal: reduceMotion ? 0 : 220

    function alpha(c: color, a: real): color { return Qt.rgba(c.r, c.g, c.b, a) }
    function hex(c) { return c.toString().slice(1, 7) }
    // Texts produced by the backend and the importer are English; the catalog translates them.
    function tr(text) { return text ? qsTranslate("Backend", text) : "" }

    function statusLabel(status) {
        switch (status) {
        case "pending": return qsTr("Identifying…")
        case "ready": return qsTr("Ready")
        case "unsupported": return qsTr("Not supported yet")
        case "invalid": return qsTr("Not recognized")
        case "missing": return qsTr("File missing")
        }
        return status
    }
    function statusColor(status) {
        switch (status) {
        case "ready": return success
        case "unsupported": return warning
        case "invalid":
        case "missing": return danger
        }
        return textMuted
    }
    function statusIcon(status) {
        switch (status) {
        case "pending": return "clock"
        case "ready": return "check-circle"
        case "unsupported": return "layers"
        case "invalid": return "alert"
        case "missing": return "x-circle"
        }
        return "info"
    }
    function reasonText(code, arg) {
        switch (code) {
        case "pif-unknown": return qsTr("This 1,984-byte image is not one of the verified NTSC or MPAL PIF dumps the client accepts.")
        case "pif-pal": return qsTr("PAL PIF dumps are not verified yet; PAL cartridges start without a PIF handoff.")
        }
        return ""
    }
    function statusDescription(entry) {
        if (!entry || !entry.status) return ""
        switch (entry.status) {
        case "pending": return qsTr("The project's importer is reading the file header.")
        case "ready": return qsTr("Identified by the CLI. Prepare compiles the cartridge offline; Play starts a native session. Compatibility of each game is not certified.")
        case "unsupported": return reasonText(entry.reasonCode, entry.reasonArg)
        case "invalid": return tr(entry.error) || qsTr("The importer did not accept this file.")
        case "missing": return qsTr("The registered file is not accessible. Reconnect its drive or remove the entry.")
        }
        return ""
    }
    function resultLabel(result) {
        switch (result) {
        case "ok": return qsTr("Last run finished normally")
        case "aot-miss": return qsTr("Last session stopped at unprepared code")
        case "failed": return qsTr("Last run failed")
        case "stopped": return qsTr("Last run was stopped")
        }
        return ""
    }
    function regionName(region) {
        switch (region) {
        case "NTSC": return qsTr("NTSC (Americas, Japan)")
        case "PAL": return qsTr("PAL (Europe, Australia)")
        case "MPAL": return qsTr("MPAL (Brazil)")
        }
        return region
    }
    function regionShort(region) { return region }
    function systemName(system) {
        switch (system) {
        case "n64": return "Nintendo 64"
        }
        return system
    }
}
