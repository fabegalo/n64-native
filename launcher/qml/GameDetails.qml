import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import NativeLauncher
import NativeLauncher.Backend

Rectangle {
    id: panel
    property string entryId: ""
    signal closeRequested()

    readonly property var entry: Launcher.revision >= 0 && entryId.length > 0 ? Launcher.entry(entryId) : ({})
    readonly property var actions: Launcher.revision >= 0 && entryId.length > 0 ? Launcher.actions(entryId) : ({})
    readonly property var saveData: Launcher.revision >= 0 && entryId.length > 0 ? Launcher.saveData(entryId) : ({})
    readonly property bool thisJob: Launcher.jobVisible && Launcher.jobEntryId === entryId
    property bool editing: false

    radius: Theme.radiusLarge
    color: Theme.surface
    border.color: Theme.border
    onEntryIdChanged: editing = false

    ConfirmDialog {
        id: removeDialog
        title: qsTr("Remove “%1” from the library?").arg(panel.entry.title || "")
        message: qsTr("Only the library entry is removed. The file, its saves and prepared caches stay on disk.")
        confirmText: qsTr("Remove")
        destructive: true
        onConfirmed: Launcher.removeEntry(panel.entryId)
    }

    FileDialog {
        id: exportDialog
        title: qsTr("Export save")
        fileMode: FileDialog.SaveFile
        onAccepted: Launcher.exportSave(panel.entryId, selectedFile)
    }
    FileDialog {
        id: importDialog
        title: qsTr("Import save")
        fileMode: FileDialog.OpenFile
        onAccepted: Launcher.importSave(panel.entryId, selectedFile)
    }

    Flickable {
        anchors.fill: parent
        anchors.margins: 1
        contentHeight: body.implicitHeight + 40
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: AppScrollBar {}

        ColumnLayout {
            id: body
            x: 20
            y: 18
            width: parent.width - 40
            spacing: 16

            RowLayout {
                Layout.fillWidth: true
                Text {
                    Layout.fillWidth: true
                    text: Theme.systemName(panel.entry.system || "").toUpperCase()
                    color: Theme.highlight
                    font.pixelSize: 11
                    font.weight: Font.Bold
                    font.letterSpacing: 1.4
                }
                IconButton { iconName: "x"; size: 30; tooltip: qsTr("Close"); onClicked: panel.closeRequested() }
            }

            CoverArt {
                Layout.alignment: Qt.AlignHCenter
                Layout.preferredWidth: Math.min(body.width, 220)
                Layout.preferredHeight: Math.round(Math.min(body.width, 220) * aspect)
                cover: panel.entry.cover || ""
                title: panel.entry.title || ""
                region: Theme.regionShort(panel.entry.region || "")
                caption: (panel.entry.badges || []).slice(0, 1).join("")
                dimmed: panel.entry.status !== "ready" && panel.entry.status !== "pending"
            }

            // Title, editable
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text {
                    visible: !panel.editing
                    Layout.fillWidth: true
                    text: panel.entry.title || ""
                    color: Theme.text
                    font.pixelSize: Theme.titleSize + 2
                    font.weight: Font.Bold
                    wrapMode: Text.WordWrap
                }
                TextField {
                    id: titleField
                    visible: panel.editing
                    Layout.fillWidth: true
                    text: panel.entry.title || ""
                    color: Theme.text
                    font.pixelSize: Theme.subtitleSize
                    selectByMouse: true
                    background: Rectangle { radius: Theme.radius; color: Theme.surfaceHigh; border.color: Theme.alpha(Theme.highlight, 0.6) }
                    onAccepted: { Launcher.renameEntry(panel.entryId, text); panel.editing = false }
                    Keys.onEscapePressed: panel.editing = false
                }
                IconButton {
                    iconName: panel.editing ? "check" : "pencil"
                    size: 30
                    tooltip: panel.editing ? qsTr("Save title") : qsTr("Rename")
                    onClicked: {
                        if (panel.editing) Launcher.renameEntry(panel.entryId, titleField.text)
                        else { titleField.text = panel.entry.title; titleField.forceActiveFocus() }
                        panel.editing = !panel.editing
                    }
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 6
                StatusBadge { status: panel.entry.status || "pending" }
                Badge { visible: (panel.entry.region || "").length > 0; text: Theme.regionName(panel.entry.region || ""); iconName: "globe" }
                Repeater {
                    model: panel.entry.badges || []
                    Badge { required property string modelData; text: modelData; tone: Theme.textMuted }
                }
            }
            Text {
                Layout.fillWidth: true
                visible: text.length > 0
                text: Theme.statusDescription(panel.entry)
                color: panel.entry.status === "ready" ? Theme.textMuted : Theme.statusColor(panel.entry.status)
                font.pixelSize: Theme.captionSize + 1
                wrapMode: Text.WordWrap
                lineHeight: 1.2
            }

            // Actions
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 10
                visible: panel.entry.kind === "game"
                AppButton {
                    Layout.fillWidth: true
                    text: panel.thisJob && Launcher.jobRunning && Launcher.jobMode === "play" ? qsTr("Running") : qsTr("Play")
                    iconName: "play"
                    variant: "primary"
                    busy: panel.thisJob && Launcher.jobRunning && Launcher.jobMode === "play"
                    available: panel.actions.canPlay === true
                    reason: Theme.tr(panel.actions.reason || "")
                    tooltip: qsTr("Prepares if needed, then starts the native machine in its own window")
                    onClicked: Launcher.play(panel.entryId)
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    AppButton {
                        Layout.fillWidth: true
                        text: qsTr("Prepare")
                        iconName: "bolt"
                        busy: panel.thisJob && Launcher.jobRunning && Launcher.jobMode === "prepare"
                        available: panel.actions.canPrepare === true
                        reason: Theme.tr(panel.actions.reason || "")
                        tooltip: qsTr("Translates the game offline and compiles its native machine, without starting it")
                        onClicked: Launcher.prepare(panel.entryId)
                    }
                    IconButton {
                        iconName: "star"
                        checked: panel.entry.favorite === true
                        tooltip: panel.entry.favorite ? qsTr("Remove from favorites") : qsTr("Add to favorites")
                        onClicked: Launcher.setFavorite(panel.entryId, !panel.entry.favorite)
                    }
                    IconButton { iconName: "folder"; tooltip: qsTr("Show file"); onClicked: Launcher.openFolder(panel.entry.path) }
                    IconButton { iconName: "refresh"; tooltip: qsTr("Identify again"); available: !panel.thisJob || !Launcher.jobRunning; onClicked: Launcher.reidentify(panel.entryId) }
                    IconButton { iconName: "trash"; tooltip: qsTr("Remove from library"); available: !(panel.thisJob && Launcher.jobRunning); tint: Theme.danger; onClicked: removeDialog.open() }
                }
            }

            // Live job for this entry
            Rectangle {
                Layout.fillWidth: true
                visible: panel.thisJob
                implicitHeight: jobColumn.implicitHeight + 24
                radius: Theme.radius
                color: Theme.surfaceSunken
                border.color: Theme.alpha(Theme.accentBright, 0.35)
                ColumnLayout {
                    id: jobColumn
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 8
                    RowLayout {
                        Layout.fillWidth: true
                        Spinner { visible: Launcher.jobRunning; size: 14 }
                        Text {
                            Layout.fillWidth: true
                            text: Launcher.jobRunning ? Theme.tr(Launcher.jobStage) : Theme.tr(Launcher.jobMessage)
                            color: Theme.text
                            font.pixelSize: Theme.captionSize + 1
                            font.weight: Font.DemiBold
                            wrapMode: Text.WordWrap
                        }
                    }
                    ProgressLine { Layout.fillWidth: true; visible: Launcher.jobRunning; value: Launcher.jobProgress }
                }
            }

            SectionTitle { text: qsTr("History"); iconName: "clock"; Layout.fillWidth: true; Layout.topMargin: 6 }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8
                InfoRow { Layout.fillWidth: true; label: qsTr("Added"); value: Launcher.formatDate(panel.entry.added || 0) }
                InfoRow { Layout.fillWidth: true; label: qsTr("Last played"); value: panel.entry.lastPlayed > 0 ? Launcher.formatDate(panel.entry.lastPlayed) : qsTr("Never") }
                InfoRow { Layout.fillWidth: true; label: qsTr("Sessions"); value: String(panel.entry.playCount || 0) }
                InfoRow { Layout.fillWidth: true; label: qsTr("Last prepared"); value: panel.entry.preparedAt > 0 ? Launcher.formatDate(panel.entry.preparedAt) : qsTr("Not yet") }
                InfoRow { Layout.fillWidth: true; label: qsTr("Last result"); value: Theme.resultLabel(panel.entry.lastResult || "") }
            }

            SectionTitle { text: qsTr("Cartridge"); iconName: "cartridge"; Layout.fillWidth: true; Layout.topMargin: 6; visible: (panel.entry.details || []).length > 0 }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: panel.entry.details || []
                    InfoRow {
                        required property var modelData
                        Layout.fillWidth: true
                        label: Theme.tr(modelData.label)
                        value: Theme.tr(modelData.value)
                        mono: modelData.mono === true
                        copyable: modelData.mono === true
                    }
                }
            }

            SectionTitle { text: qsTr("Save data"); iconName: "chip"; Layout.fillWidth: true; Layout.topMargin: 6; visible: panel.entry.kind === "game" }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8
                visible: panel.entry.kind === "game"
                InfoRow { Layout.fillWidth: true; visible: panel.saveData.available === true; label: qsTr("Memory"); value: Theme.tr(panel.saveData.kind || "") }
                InfoRow { Layout.fillWidth: true; visible: panel.saveData.available === true; label: qsTr("Size"); value: Launcher.formatSize(panel.saveData.size || 0) }
                InfoRow { Layout.fillWidth: true; visible: panel.saveData.available === true; label: qsTr("Last written"); value: Launcher.formatDate(panel.saveData.modified || 0) }
                InfoRow { Layout.fillWidth: true; visible: panel.saveData.available === true; label: qsTr("Location"); value: panel.saveData.path || ""; mono: true; copyable: true }
                Text {
                    Layout.fillWidth: true
                    visible: panel.saveData.available !== true
                    text: qsTr("No save memory yet. The game writes it during a session, through its own cartridge or backup hardware.")
                    color: Theme.textFaint
                    font.pixelSize: Theme.captionSize
                    wrapMode: Text.WordWrap
                }
                RowLayout {
                    Layout.fillWidth: true
                    visible: panel.saveData.available === true
                    spacing: 8
                    AppButton { Layout.fillWidth: true; compact: true; text: qsTr("Export…"); iconName: "download"; onClicked: exportDialog.open() }
                    AppButton {
                        Layout.fillWidth: true; compact: true; text: qsTr("Import…"); iconName: "upload"
                        available: !Launcher.jobRunning
                        reason: qsTr("Close the running session first")
                        onClicked: importDialog.open()
                    }
                    IconButton { iconName: "folder"; tooltip: qsTr("Show save file"); onClicked: Launcher.openFolder(panel.saveData.path) }
                }
            }

            SectionTitle { text: qsTr("File"); iconName: "file"; Layout.fillWidth: true; Layout.topMargin: 6 }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8
                InfoRow { Layout.fillWidth: true; label: qsTr("Location"); value: panel.entry.path || ""; mono: true; copyable: true }
                InfoRow { Layout.fillWidth: true; label: qsTr("Size"); value: panel.entry.size > 0 ? Launcher.formatSize(panel.entry.size) : "" }
            }
            Text {
                Layout.fillWidth: true
                Layout.topMargin: 4
                text: qsTr("The original file is only read. Preparation output, saves and diagnostics stay in the project's .local folder.")
                color: Theme.textFaint
                font.pixelSize: Theme.captionSize
                wrapMode: Text.WordWrap
            }
        }
    }
}
