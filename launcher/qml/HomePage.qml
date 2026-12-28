import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NativeLauncher
import NativeLauncher.Backend

Flickable {
    id: page
    signal navigate(int index)
    signal showGame(string id)
    signal requestImport()

    contentHeight: column.implicitHeight + Theme.pagePadding * 2
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: AppScrollBar {}

    readonly property var featured: {
        Launcher.revision
        const last = Launcher.lastPlayed
        if (last.id) return last
        const id = Launcher.recentGames.idAt(0)
        return id.length > 0 ? Launcher.entry(id) : ({})
    }
    readonly property var featuredActions: Launcher.revision >= 0 && featured.id ? Launcher.actions(featured.id) : ({})
    readonly property var tools: Launcher.toolchain

    ColumnLayout {
        id: column
        x: Theme.pagePadding
        y: Theme.pagePadding
        width: page.width - Theme.pagePadding * 2
        spacing: 24

        // Hero: the project banner.
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(150, Math.min(280, width / Launcher.brand.bannerAspect))
            radius: Theme.radiusLarge
            color: Theme.surfaceSunken
            border.color: Theme.border
            clip: true
            Image {
                anchors.fill: parent
                anchors.margins: 1
                source: "qrc:/assets/banner.webp"
                fillMode: Image.PreserveAspectCrop
                verticalAlignment: Image.AlignTop
                asynchronous: true
                smooth: true
                mipmap: true
                sourceSize.width: Math.ceil(width * Screen.devicePixelRatio)
            }
            Rectangle {
                anchors.fill: parent
                radius: parent.radius
                color: "transparent"
                border.color: Theme.alpha(Theme.accentBright, 0.25)
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 20
            Column {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    text: Launcher.brand.system.toUpperCase()
                    color: Theme.highlight
                    font.pixelSize: 11
                    font.weight: Font.Bold
                    font.letterSpacing: 1.6
                }
                Text {
                    width: parent.width
                    text: Launcher.lastPlayed.id ? qsTr("Welcome back") : qsTr("Welcome to %1").arg(Launcher.brand.name)
                    color: Theme.text
                    font.pixelSize: Theme.headlineSize
                    font.weight: Font.Bold
                    elide: Text.ElideRight
                }
                Text {
                    width: parent.width
                    text: Theme.tr(Launcher.brand.tagline)
                    color: Theme.textMuted
                    font.pixelSize: Theme.bodySize
                    wrapMode: Text.WordWrap
                }
            }
            AppButton {
                text: qsTr("Add games")
                iconName: "plus"
                onClicked: page.requestImport()
            }
            AppButton {
                text: qsTr("Open library")
                iconName: "library"
                variant: "primary"
                onClicked: page.navigate(1)
            }
        }

        GridLayout {
            Layout.fillWidth: true
            columns: page.width > 1080 ? 2 : 1
            columnSpacing: 20
            rowSpacing: 20

            // Continue / featured
            Card {
                Layout.fillWidth: true
                Layout.preferredWidth: 3
                Layout.fillHeight: true
                glow: page.featured.id !== undefined
                Item {
                    anchors.fill: parent
                    implicitHeight: page.featured.id ? featuredRow.implicitHeight : empty.implicitHeight
                    EmptyState {
                        id: empty
                        anchors.fill: parent
                        visible: !page.featured.id
                        compact: true
                        iconName: "cartridge"
                        title: qsTr("Your library is empty")
                        message: qsTr("Add your own game dumps or a folder. Files are referenced where they are; nothing is copied.")
                        AppButton { text: qsTr("Add games"); iconName: "plus"; variant: "primary"; onClicked: page.requestImport() }
                    }
                    RowLayout {
                        id: featuredRow
                        anchors.fill: parent
                        visible: page.featured.id !== undefined
                        spacing: 22
                        CoverArt {
                            Layout.preferredWidth: 150
                            Layout.preferredHeight: Math.round(150 * aspect)
                            Layout.alignment: Qt.AlignTop
                            cover: page.featured.cover || ""
                            title: page.featured.title || ""
                            region: Theme.regionShort(page.featured.region || "")
                            caption: (page.featured.badges || []).slice(0, 1).join("")
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.alignment: Qt.AlignTop
                            spacing: 8
                            Text {
                                text: (Launcher.lastPlayed.id ? qsTr("Continue playing") : qsTr("Recently added")).toUpperCase()
                                color: Theme.highlight
                                font.pixelSize: 11
                                font.weight: Font.Bold
                                font.letterSpacing: 1.4
                            }
                            Text {
                                Layout.fillWidth: true
                                text: page.featured.title || ""
                                color: Theme.text
                                font.pixelSize: Theme.titleSize + 2
                                font.weight: Font.Bold
                                wrapMode: Text.WordWrap
                                maximumLineCount: 2
                                elide: Text.ElideRight
                            }
                            Flow {
                                Layout.fillWidth: true
                                spacing: 6
                                StatusBadge { status: page.featured.status || "pending"; small: true }
                                Badge { visible: (page.featured.region || "").length > 0; small: true; text: Theme.regionName(page.featured.region || ""); iconName: "globe" }
                                Repeater {
                                    model: page.featured.badges || []
                                    Badge { required property string modelData; small: true; text: modelData; tone: Theme.textMuted }
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: page.featured.lastPlayed > 0
                                      ? qsTr("Last played %1 · %2 session(s)").arg(Launcher.formatDate(page.featured.lastPlayed)).arg(page.featured.playCount)
                                      : qsTr("Not played yet")
                                color: Theme.textFaint
                                font.pixelSize: Theme.captionSize + 1
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.topMargin: 4
                                spacing: 4
                                InfoRow { Layout.fillWidth: true; labelWidth: 96; label: qsTr("File"); value: page.featured.fileName || "" }
                                InfoRow { Layout.fillWidth: true; labelWidth: 96; label: qsTr("Size"); value: page.featured.size > 0 ? Launcher.formatSize(page.featured.size) : "" }
                                InfoRow {
                                    Layout.fillWidth: true
                                    labelWidth: 96
                                    label: qsTr("Prepared")
                                    value: page.featured.preparedAt > 0 ? Launcher.formatDate(page.featured.preparedAt) : qsTr("Not yet")
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: !page.featuredActions.canPlay && text.length > 0
                                text: Theme.tr(page.featuredActions.reason || "")
                                color: Theme.warning
                                font.pixelSize: Theme.captionSize + 1
                                wrapMode: Text.WordWrap
                            }
                            Item { Layout.fillHeight: true }
                            RowLayout {
                                spacing: 10
                                AppButton {
                                    text: qsTr("Play")
                                    iconName: "play"
                                    variant: "primary"
                                    available: page.featuredActions.canPlay === true
                                    reason: Theme.tr(page.featuredActions.reason || "")
                                    onClicked: Launcher.play(page.featured.id)
                                }
                                AppButton {
                                    text: qsTr("Details")
                                    iconName: "chevron-right"
                                    variant: "ghost"
                                    onClicked: page.showGame(page.featured.id)
                                }
                            }
                        }
                    }
                }
            }

            // Setup checklist: what Prepare and Play need on this computer.
            Card {
                Layout.fillWidth: true
                Layout.preferredWidth: 2
                Layout.fillHeight: true
                ColumnLayout {
                    anchors.fill: parent
                    spacing: 14
                    SectionTitle { text: qsTr("Setup"); iconName: "shield"; Layout.fillWidth: true }
                    Repeater {
                        model: {
                            const items = [
                                { ok: Launcher.hostSupported, icon: "monitor", title: qsTr("Host"),
                                  detail: Launcher.hostSupported ? Launcher.platformName : qsTr("Native sessions need Windows x64 for now"), page: 4 },
                                { ok: page.tools.pythonReady === true, icon: "code", title: qsTr("Python"),
                                  detail: page.tools.checked ? (page.tools.pythonReady ? page.tools.tools[0].version : Theme.tr(page.tools.problem)) : qsTr("Checking…"), page: 3 },
                                { ok: page.tools.buildReady === true, icon: "wrench", title: qsTr("C++ build tools"),
                                  detail: page.tools.checked ? (page.tools.buildReady ? qsTr("Preparation tools found") : page.tools.autoSetup ? qsTr("Automatic setup on first preparation") : Theme.tr(page.tools.problem)) : qsTr("Checking…"), page: 3 }
                            ]
                            for (const slot of Launcher.firmwareSlots)
                                items.push({ ok: slot.ready || slot.optional === true, icon: slot.icon, title: Theme.tr(slot.title),
                                             detail: slot.ready ? qsTr("Installed") : slot.optional ? (slot.optionalNote ? Theme.tr(slot.optionalNote) : qsTr("Not needed by your library yet"))
                                                                                                    : Theme.tr(slot.expected), page: 2 })
                            items.push({ ok: Launcher.gameCount > 0, icon: "library", title: qsTr("Library"),
                                         detail: qsTr("%1 game(s), %2 ready").arg(Launcher.gameCount).arg(Launcher.readyCount), page: 1 })
                            return items
                        }
                        delegate: Rectangle {
                            required property var modelData
                            Layout.fillWidth: true
                            implicitHeight: 52
                            radius: Theme.radius
                            color: checkMouse.containsMouse ? Theme.surfaceHover : Theme.surfaceSunken
                            border.color: Theme.border
                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 12
                                anchors.rightMargin: 12
                                spacing: 12
                                Icon { name: modelData.icon; size: 18; color: Theme.textMuted }
                                Column {
                                    Layout.fillWidth: true
                                    spacing: 2
                                    Text { text: modelData.title; color: Theme.text; font.pixelSize: Theme.bodySize - 1; font.weight: Font.DemiBold }
                                    Text {
                                        width: parent.width
                                        text: modelData.detail
                                        color: Theme.textFaint
                                        font.pixelSize: Theme.captionSize
                                        elide: Text.ElideRight
                                    }
                                }
                                Icon {
                                    name: modelData.ok ? "check-circle" : "alert"
                                    size: 18
                                    stroke: 2
                                    color: modelData.ok ? Theme.success : Theme.warning
                                }
                            }
                            MouseArea {
                                id: checkMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: page.navigate(modelData.page)
                            }
                        }
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 14
            StatTile { Layout.fillWidth: true; value: String(Launcher.gameCount); label: qsTr("Games in the library"); tone: Theme.text }
            StatTile { Layout.fillWidth: true; value: String(Launcher.readyCount); label: qsTr("Identified and ready"); tone: Theme.success }
            StatTile { Layout.fillWidth: true; value: String(Launcher.preparedCount); label: qsTr("Prepared natively"); tone: Theme.highlight }
            StatTile { Layout.fillWidth: true; value: String(Launcher.attentionCount); label: qsTr("Need attention"); tone: Launcher.attentionCount > 0 ? Theme.warning : Theme.textMuted }
        }

        SectionTitle {
            Layout.fillWidth: true
            visible: Launcher.recentGames.count > 0
            text: qsTr("Recent")
            iconName: "clock"
            hint: qsTr("Last played first, then newly added")
            AppButton { text: qsTr("See all"); compact: true; variant: "ghost"; onClicked: page.navigate(1) }
        }
        ListView {
            id: recent
            Layout.fillWidth: true
            // A horizontal view ignores topMargin, so each card is shifted GameCard.bleed down
            // instead and the view reaches that far into the page padding: the hover lift and
            // glow ring stay visible and the covers line up with the section title.
            Layout.leftMargin: -10
            Layout.rightMargin: -10
            Layout.preferredHeight: visible ? 150 * Theme.coverAspect + 102 : 0
            visible: Launcher.recentGames.count > 0
            orientation: ListView.Horizontal
            spacing: 18
            clip: true
            leftMargin: 10
            rightMargin: 10
            model: Launcher.recentGames
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.horizontal: AppScrollBar {}
            delegate: GameCard {
                required entryId
                required title
                required region
                required cover
                required status
                required favorite
                required property var badges
                required property real preparedAt
                // ListView owns y, so the bleed offset goes through a transform.
                transform: Translate { y: bleed }
                width: 150
                caption: badges.length > 0 ? badges[0] : ""
                prepared: preparedAt > 0
                running: Launcher.jobRunning && Launcher.jobEntryId === entryId
                onActivated: page.showGame(entryId)
                onOpened: page.showGame(entryId)
                onPlayRequested: Launcher.play(entryId)
            }
        }
    }
}
