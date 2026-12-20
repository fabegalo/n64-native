import QtQuick
import NativeLauncher
import NativeLauncher.Backend

// Local artwork when the user has some, otherwise a generated cartridge: a charcoal
// shell with grip ridges and a label whose colours derive from the title.
// Original artwork only; it does not reproduce any retail label or logo.
Item {
    id: art
    property string cover: ""
    property string title: ""
    property string region: ""
    property string caption: ""   // system name
    property bool dimmed: false
    property bool compact: false  // thumbnails: shapes only
    property real radius: Theme.radius
    readonly property real aspect: Theme.coverAspect
    readonly property bool hasImage: cover.length > 0 && image.status === Image.Ready

    readonly property var labelPalettes: [
        ["#2f6bff", "#0a1a4d"], ["#e8332b", "#470c09"], ["#f6c218", "#4d3a03"], ["#1fae5b", "#06331b"],
        ["#8b5cf6", "#25124f"], ["#06b6d4", "#05313b"], ["#f97316", "#4a1e05"], ["#ec4899", "#4a0e2c"]
    ]
    function hash(text) {
        let h = 7
        for (let i = 0; i < text.length; ++i) h = (h * 31 + text.charCodeAt(i)) | 0
        return Math.abs(h)
    }
    readonly property var colors: labelPalettes[hash(title) % labelPalettes.length]

    // Shell
    Rectangle {
        id: shell
        anchors.fill: parent
        visible: !art.hasImage
        radius: art.radius
        gradient: Gradient {
            GradientStop { position: 0.0; color: "#2a2e38" }
            GradientStop { position: 1.0; color: "#121419" }
        }
        border.color: Theme.alpha("#ffffff", 0.12)

        // Grip ridges along the top edge
        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            y: parent.height * 0.045
            spacing: shell.width * 0.035
            Repeater {
                model: 9
                Rectangle {
                    width: Math.max(2, shell.width * 0.05)
                    height: Math.max(3, shell.height * 0.05)
                    radius: width / 2
                    color: Theme.alpha("#000000", 0.35)
                    border.color: Theme.alpha("#ffffff", 0.06)
                }
            }
        }
        // Label
        Rectangle {
            id: label
            x: parent.width * 0.08
            y: parent.height * 0.15
            width: parent.width * 0.84
            height: parent.height * 0.66
            radius: Math.max(3, art.radius * 0.5)
            clip: true
            gradient: Gradient {
                GradientStop { position: 0.0; color: art.colors[0] }
                GradientStop { position: 1.0; color: art.colors[1] }
            }
            border.color: Theme.alpha("#000000", 0.4)

            // Diagonal light bands
            Repeater {
                model: 3
                Rectangle {
                    required property int index
                    width: label.width * 0.22 - index * label.width * 0.05
                    height: label.height * 2
                    x: label.width * (0.52 + index * 0.17)
                    y: -label.height * 0.5
                    rotation: 24
                    color: Theme.alpha("#ffffff", 0.10 - index * 0.025)
                }
            }
            // Four-colour strip (decoration)
            Row {
                x: label.width * 0.07
                y: label.height * 0.1
                spacing: Math.max(1, label.width * 0.015)
                visible: !art.compact
                Repeater {
                    model: Theme.deco
                    Rectangle {
                        required property color modelData
                        width: label.width * 0.065
                        height: width
                        radius: width * 0.25
                        color: modelData
                        border.color: Theme.alpha("#000000", 0.25)
                    }
                }
            }
            Text {
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: label.width * 0.07
                visible: !art.compact && art.region.length > 0
                text: art.region
                color: Theme.alpha("#ffffff", 0.85)
                font.pixelSize: Math.max(7, label.width * 0.06)
                font.weight: Font.Bold
                font.letterSpacing: 0.8
            }
            Text {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.margins: label.width * 0.07
                visible: !art.compact
                text: art.title
                color: "#ffffff"
                style: Text.Raised
                styleColor: Theme.alpha("#000000", 0.45)
                font.pixelSize: Math.max(10, label.width * 0.1)
                font.weight: Font.Black
                wrapMode: Text.WordWrap
                maximumLineCount: 3
                elide: Text.ElideRight
                lineHeight: 0.95
            }
        }
        // Caption under the label
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            y: label.y + label.height + (parent.height - label.y - label.height) * 0.22
            visible: !art.compact && art.caption.length > 0
            text: art.caption.toUpperCase()
            color: Theme.alpha("#ffffff", 0.5)
            font.pixelSize: Math.max(6, shell.width * 0.045)
            font.weight: Font.Bold
            font.letterSpacing: 2
        }
        // Edge connector notch
        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            width: parent.width * 0.5
            height: Math.max(2, parent.height * 0.035)
            radius: height / 2
            color: Theme.alpha("#000000", 0.45)
        }
    }
    Rectangle {
        anchors.fill: parent
        visible: art.hasImage
        radius: art.radius
        color: Theme.surfaceSunken
        border.color: Theme.alpha("#ffffff", 0.08)
    }
    Image {
        id: image
        anchors.fill: parent
        anchors.margins: 1
        visible: art.hasImage
        source: art.cover
        asynchronous: true
        fillMode: Image.PreserveAspectCrop
        sourceSize.width: Math.ceil(width * Screen.devicePixelRatio)
        smooth: true
        mipmap: true
    }
    Rectangle {
        anchors.fill: parent
        radius: art.radius
        visible: art.dimmed
        color: Theme.alpha("#000000", 0.5)
    }
}
