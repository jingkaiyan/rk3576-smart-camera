import QtQuick 2.15

Rectangle {
    id: button
    property string label: ""
    property bool primary: false
    property bool selected: false
    signal clicked()
    implicitWidth: 100
    implicitHeight: 36
    radius: 7
    opacity: enabled ? 1 : 0.4
    color: primary ? (pointer.pressed ? "#54c8b9" : "#77e1ce")
                   : selected ? "#203b3b" : pointer.containsMouse ? "#263340" : "#1b2632"
    border.color: primary ? "#77e1ce" : selected ? "#477c73" : "#34414e"
    Text {
        anchors.centerIn: parent
        text: button.label
        color: button.primary ? "#0d2526" : button.selected ? "#a3f1df" : "#c5d0dc"
        font.pixelSize: 13
        font.weight: button.primary ? Font.DemiBold : Font.Normal
    }
    MouseArea {
        id: pointer
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: button.clicked()
    }
}
