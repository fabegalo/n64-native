import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import NativeLauncher
import NativeLauncher.Backend

Flickable {
    id: page
    signal requestFolder()

    contentHeight: column.implicitHeight + Theme.pagePadding * 2
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: AppScrollBar {}

    readonly property var tools: Launcher.toolchain

    FileDialog {
        id: pythonDialog
        title: qsTr("Choose the Python interpreter")
        onAccepted: Launcher.setPythonPath(selectedFile)
    }

    ColumnLayout {
        id: column
        x: Theme.pagePadding
        y: Theme.pagePadding
        width: Math.min(page.width - Theme.pagePadding * 2, 980)
        spacing: 22

        PageHeader {
            Layout.fillWidth: true
            title: qsTr("Settings")
            subtitle: qsTr("Stored in %1").arg(Launcher.dataDir)
        }

        Card {
            Layout.fillWidth: true
            visible: typeof AchievementAccount !== "undefined"
            SettingRow {
                anchors.fill: parent
                title: "RetroAchievements"
                description: qsTr("Casual achievements in interactive sessions with the saved account. Sign out to disable.")
                iconName: "globe"
                AppButton {
                    text: qsTr("Account")
                    compact: true
                    enabled: typeof AchievementAccount !== "undefined" && AchievementAccount.enabled
                    onClicked: AchievementAccount.trigger()
                }
            }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 18
                SectionTitle { text: qsTr("Appearance"); iconName: "sparkles"; Layout.fillWidth: true }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Language")
                    description: qsTr("Automatic follows the system language.")
                    iconName: "globe"
                    AppComboBox {
                        textRole: "label"
                        valueRole: "key"
                        model: [
                            { key: "auto", label: qsTr("Automatic") },
                            { key: "en", label: "English" },
                            { key: "pt-BR", label: "Português (Brasil)" }
                        ]
                        currentIndex: Math.max(0, ["auto", "en", "pt-BR"].indexOf(Launcher.language))
                        onActivated: Launcher.language = currentValue
                    }
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Library view")
                    iconName: "grid"
                    AppComboBox {
                        textRole: "label"
                        valueRole: "key"
                        model: [{ key: "grid", label: qsTr("Grid") }, { key: "list", label: qsTr("List") }]
                        currentIndex: Launcher.libraryView === "list" ? 1 : 0
                        onActivated: Launcher.libraryView = currentValue
                    }
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Reduce motion")
                    description: qsTr("Disables hover lifts and animated transitions.")
                    iconName: "eye"
                    AppSwitch { checked: Launcher.reduceMotion; onToggled: Launcher.reduceMotion = checked }
                }
            }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 14
                SectionTitle {
                    text: qsTr("Library folders")
                    iconName: "folder"
                    hint: qsTr("Scanned for new files")
                    Layout.fillWidth: true
                    AppButton { text: qsTr("Add folder"); iconName: "plus"; compact: true; onClicked: page.requestFolder() }
                }
                Repeater {
                    model: Launcher.folders
                    delegate: Rectangle {
                        required property string modelData
                        Layout.fillWidth: true
                        implicitHeight: 46
                        radius: Theme.radius
                        color: Theme.surfaceSunken
                        border.color: Theme.border
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 14
                            anchors.rightMargin: 6
                            spacing: 10
                            Icon { name: "folder"; size: 16; color: Theme.textMuted }
                            Text {
                                Layout.fillWidth: true
                                text: modelData
                                color: Theme.text
                                font.family: Launcher.monoFamily
                                font.pixelSize: Theme.captionSize + 1
                                elide: Text.ElideMiddle
                            }
                            IconButton { iconName: "external"; size: 30; tooltip: qsTr("Open"); onClicked: Launcher.openFolder(modelData) }
                            IconButton { iconName: "x"; size: 30; tooltip: qsTr("Stop scanning this folder"); onClicked: Launcher.removeFolder(modelData) }
                        }
                    }
                }
                Text {
                    visible: Launcher.folders.length === 0
                    text: qsTr("No folders. Files added individually are still kept.")
                    color: Theme.textFaint
                    font.pixelSize: Theme.captionSize + 1
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Scan folders on start")
                    description: qsTr("New files are added and changed ones identified again.")
                    iconName: "refresh"
                    AppSwitch { checked: Launcher.scanOnStart; onToggled: Launcher.scanOnStart = checked }
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Download covers")
                    description: qsTr("Get missing covers from Libretro by game title. Local images take priority.")
                    iconName: "download"
                    AppSwitch { checked: Launcher.downloadCovers; onToggled: Launcher.downloadCovers = checked }
                }
            }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 16
                SectionTitle {
                    text: qsTr("Preparation tools")
                    iconName: "wrench"
                    hint: qsTr("Detected, never installed")
                    Layout.fillWidth: true
                    AppButton {
                        text: qsTr("Check again")
                        iconName: "refresh"
                        compact: true
                        busy: Launcher.toolchainChecking
                        onClicked: Launcher.checkToolchain()
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("Prepare runs the project's client: Python and the offline compiler generate native C++ for the cartridge, then CMake, Ninja and the pinned Clang build it; glslc builds the GPU shaders once. A running session never invokes a compiler.")
                    color: Theme.textMuted
                    font.pixelSize: Theme.captionSize + 1
                    wrapMode: Text.WordWrap
                }
                Repeater {
                    model: page.tools.tools || []
                    delegate: Rectangle {
                        required property var modelData
                        Layout.fillWidth: true
                        implicitHeight: 52
                        radius: Theme.radius
                        color: Theme.surfaceSunken
                        border.color: Theme.border
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 14
                            anchors.rightMargin: 14
                            spacing: 12
                            Icon { name: modelData.found ? "check-circle" : "x-circle"; size: 18; stroke: 2; color: modelData.found ? Theme.success : Theme.danger }
                            Text { Layout.preferredWidth: 90; text: modelData.name; color: Theme.text; font.pixelSize: Theme.bodySize - 1; font.weight: Font.DemiBold }
                            Column {
                                Layout.fillWidth: true
                                spacing: 2
                                Text { width: parent.width; text: modelData.found ? modelData.version : qsTr("Not found"); color: modelData.found ? Theme.textMuted : Theme.danger; font.pixelSize: Theme.captionSize + 1; elide: Text.ElideRight }
                                Text { width: parent.width; visible: modelData.found; text: modelData.path; color: Theme.textFaint; font.family: Launcher.monoFamily; font.pixelSize: Theme.captionSize; elide: Text.ElideMiddle }
                            }
                        }
                    }
                }
                Text {
                    Layout.fillWidth: true
                    visible: (page.tools.environment || "").length > 0
                    text: page.tools.environment === "inherited" ? qsTr("Environment: inherited from the launcher's process")
                                                                : qsTr("Environment: Visual Studio developer shell (%1)").arg(page.tools.environment)
                    color: Theme.textFaint
                    font.pixelSize: Theme.captionSize
                    wrapMode: Text.WrapAnywhere
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Python interpreter")
                    description: Launcher.pythonPath.length > 0 ? Launcher.pythonPath : qsTr("Automatic: py -3, python or python3 from PATH")
                    iconName: "code"
                    Row {
                        spacing: 8
                        AppButton { text: qsTr("Choose…"); compact: true; onClicked: pythonDialog.open() }
                        AppButton { visible: Launcher.pythonPath.length > 0; text: qsTr("Automatic"); compact: true; variant: "ghost"; onClicked: Launcher.clearPythonPath() }
                    }
                }
                SettingRow {
                    Layout.fillWidth: true
                    visible: Qt.platform.os === "windows"
                    title: qsTr("Visual Studio developer environment")
                    description: qsTr("When CMake, Ninja or the Windows SDK are not on PATH, use the newest Visual Studio C++ installation (VsDevCmd). Prepare and Play always run inside it.")
                    iconName: "terminal"
                    AppSwitch {
                        checked: Launcher.devEnvironment !== "inherit"
                        onToggled: Launcher.devEnvironment = checked ? "auto" : "inherit"
                    }
                }
            }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 12
                SectionTitle { text: qsTr("Storage"); iconName: "memory"; Layout.fillWidth: true }
                InfoRow { Layout.fillWidth: true; labelWidth: 170; label: Launcher.packaged ? qsTr("Installed package") : qsTr("Project checkout"); value: Launcher.root; mono: true; copyable: true }
                InfoRow { Layout.fillWidth: true; labelWidth: 170; label: qsTr("Library and settings"); value: Launcher.dataDir; mono: true; copyable: true }
                InfoRow { Layout.fillWidth: true; labelWidth: 170; label: qsTr("Preparations and saves"); value: Launcher.cliDataDir; mono: true; copyable: true }
                Text {
                    Layout.fillWidth: true
                    text: Launcher.packaged ? qsTr("Library, settings, toolchains, prepared cartridges and saves live in the package folder's .local folder. Keep it when you move to a newer package.")
                                            : qsTr("Prepared cartridges, saves and diagnostics are written by the client under the checkout's ignored .local folder.")
                    color: Theme.textFaint
                    font.pixelSize: Theme.captionSize + 1
                    wrapMode: Text.WordWrap
                }
                RowLayout {
                    spacing: 10
                    AppButton { text: qsTr("Open data folder"); iconName: "folder"; compact: true; onClicked: Launcher.openFolder(Launcher.dataDir) }
                    AppButton { text: qsTr("Open preparations and saves"); iconName: "folder"; compact: true; variant: "ghost"; onClicked: Launcher.openFolder(Launcher.cliDataDir) }
                }
            }
        }
    }
}
