import QtQuick
import NativeLauncher

// The launcher's mark: a stylised blue cartridge with grip ridges and a striped label
// on a dark tile. Original artwork; app-icon.svg draws the same shape.
Item {
    id: mark
    property real size: 38
    width: size
    height: size

    Rectangle {
        anchors.fill: parent
        radius: mark.size * 0.26
        gradient: Gradient {
            GradientStop { position: 0; color: "#1a2032" }
            GradientStop { position: 1; color: "#070a12" }
        }
        border.color: Theme.alpha(Theme.accent, 0.6)
        border.width: Math.max(1, mark.size / 38)
    }
    // Cartridge body
    Rectangle {
        id: body
        x: mark.size * 0.2
        y: mark.size * 0.2
        width: mark.size * 0.6
        height: mark.size * 0.6
        radius: mark.size * 0.08
        color: Theme.accent
        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            y: body.height * 0.08
            spacing: body.width * 0.09
            Repeater {
                model: 4
                Rectangle {
                    width: body.width * 0.1
                    height: body.height * 0.12
                    radius: width / 2
                    color: Theme.accentDeep
                }
            }
        }
        // Label with three stripes
        Rectangle {
            x: body.width * 0.14
            y: body.height * 0.32
            width: body.width * 0.72
            height: body.height * 0.5
            radius: body.width * 0.06
            color: "#f2f5fb"
            clip: true
            Repeater {
                model: 3
                Rectangle {
                    required property int index
                    width: parent.width * 0.2
                    height: parent.height * 2
                    x: parent.width * (0.18 + index * 0.24)
                    y: -parent.height * 0.5
                    rotation: 24
                    color: Theme.deco[index === 0 ? 0 : index === 1 ? 2 : 3]
                }
            }
        }
    }
}
