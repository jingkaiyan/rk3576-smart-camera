import QtQuick 2.15

Item {
    id: control
    property string label: ""
    property real value: 0
    property real minimum: 0
    property real maximum: 1
    property real neutral: 0
    property string displayValue: Math.round(value * 100) + "%"
    implicitHeight: 44
    Text {
        text: control.label
        color: "#bbc7d2"
        font.pixelSize: 13
    }
    Text {
        anchors.right: parent.right
        text: control.displayValue
        color: "#e0e9ef"
        font.pixelSize: 12
        font.family: "monospace"
    }
    Item {
        id: track
        y: 22
        width: parent.width
        height: 20
        Rectangle {
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width
            height: 3
            radius: 1.5
            color: "#35414c"
        }
        Rectangle {
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width * (control.value - control.minimum) / (control.maximum - control.minimum)
            height: 3
            radius: 1.5
            color: "#70d8c4"
        }
        Rectangle {
            x: (track.width - width) * (control.value - control.minimum) / (control.maximum - control.minimum)
            anchors.verticalCenter: parent.verticalCenter
            width: 11
            height: 11
            radius: 5.5
            color: "#c7f6e8"
            border.width: 2
            border.color: "#69cbb7"
        }
        MouseArea {
            anchors.fill: parent
            cursorShape: Qt.PointingHandCursor
            function setFromPosition(position) {
                var ratio = Math.max(0, Math.min(1, position / width))
                control.value = control.minimum + ratio * (control.maximum - control.minimum)
            }
            onPressed: setFromPosition(mouse.x)
            onPositionChanged: if (pressed) setFromPosition(mouse.x)
            onDoubleClicked: control.value = control.neutral
        }
    }
}
