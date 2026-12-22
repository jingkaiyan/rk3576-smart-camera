import QtQuick 2.15

Item {
    id: overlay
    property var boxes: []
    property bool showMotionDebug: false
    property var region: ({enabled: false})
    property real aspectRatio: 16 / 9
    property rect pictureRect: Qt.rect(0, 0, 0, 0)
    property bool selecting: false
    signal regionSelected(real x, real y, real w, real h)

    readonly property real fittedWidth: Math.min(width, height * aspectRatio)
    readonly property real fittedHeight: fittedWidth / aspectRatio
    readonly property bool hasPictureRect: pictureRect.width > 0 && pictureRect.height > 0
    readonly property real contentWidth: hasPictureRect ? pictureRect.width : fittedWidth
    readonly property real contentHeight: hasPictureRect ? pictureRect.height : fittedHeight
    readonly property real leftPadding: hasPictureRect ? pictureRect.x : (width - fittedWidth) / 2
    readonly property real topPadding: hasPictureRect ? pictureRect.y : (height - fittedHeight) / 2
    clip: true

    function framePoint(x, y) {
        return Qt.point((x - leftPadding) / contentWidth, (y - topPadding) / contentHeight)
    }

    function boundedPoint(x, y) {
        var point = framePoint(x, y)
        return Qt.point(Math.max(0, Math.min(1, point.x)), Math.max(0, Math.min(1, point.y)))
    }

    Rectangle {
        z: 1
        visible: overlay.selecting && selection.pressed
        x: overlay.leftPadding + Math.min(selection.start.x, selection.end.x) * overlay.contentWidth
        y: overlay.topPadding + Math.min(selection.start.y, selection.end.y) * overlay.contentHeight
        width: Math.abs(selection.end.x - selection.start.x) * overlay.contentWidth
        height: Math.abs(selection.end.y - selection.start.y) * overlay.contentHeight
        color: "#224c9bf0"
        border.color: "#8dc8ff"
        border.width: 2
    }
    MouseArea {
        id: selection
        anchors.fill: parent
        z: 2
        enabled: overlay.selecting && overlay.contentWidth > 0 && overlay.contentHeight > 0
        cursorShape: Qt.CrossCursor
        preventStealing: true
        property point start
        property point end

        onPressed: {
            var point = overlay.framePoint(mouse.x, mouse.y)
            if (point.x < 0 || point.x > 1 || point.y < 0 || point.y > 1) {
                mouse.accepted = false
                return
            }
            start = point
            end = point
        }
        onPositionChanged: if (pressed) end = overlay.boundedPoint(mouse.x, mouse.y)
        onReleased: {
            end = overlay.boundedPoint(mouse.x, mouse.y)
            var w = Math.abs(end.x - start.x)
            var h = Math.abs(end.y - start.y)
            if (w >= 0.05 && h >= 0.05)
                overlay.regionSelected(Math.min(start.x, end.x), Math.min(start.y, end.y), w, h)
        }
    }
    Rectangle {
        objectName: "roiRegionBox"
        visible: overlay.region.enabled === true
        x: overlay.leftPadding + (overlay.region.x || 0) * overlay.contentWidth
        y: overlay.topPadding + (overlay.region.y || 0) * overlay.contentHeight
        width: (overlay.region.w || 0) * overlay.contentWidth
        height: (overlay.region.h || 0) * overlay.contentHeight
        color: "transparent"
        border.width: 2
        border.color: overlay.region.phase === "Waiting" ? "#8394a2"
                    : overlay.region.occupied ? "#ffb65c" : "#699bdf"
    }
    Repeater {
        // Keep delegates while the target count is unchanged; update their properties.
        model: overlay.boxes.length
        Rectangle {
            objectName: box.motion === true ? "motionRegionBox" : "personDetectionBox"
            visible: box.motion !== true || overlay.showMotionDebug
            readonly property var box: overlay.boxes[index] || ({x:0, y:0, w:0, h:0, score:0, label:""})
            x: overlay.leftPadding + box.x * overlay.contentWidth
            y: overlay.topPadding + box.y * overlay.contentHeight
            width: box.w * overlay.contentWidth
            height: box.h * overlay.contentHeight
            color: "transparent"
            border.color: box.motion === true ? "#ffb65c" : "#8bf0be"
            border.width: 2
            Rectangle {
                x: 0
                y: parent.y >= 22 ? -21 : 0
                width: caption.width + 10
                height: 21
                color: "#dd163c32"
                Text {
                    id: caption
                    anchors.centerIn: parent
                    text: box.motion === true ? box.label : box.label + " " + Math.round(box.score * 100) + "%"
                    textFormat: Text.PlainText
                    color: "#d6ffe6"
                    font.pixelSize: 11
                }
            }
        }
    }
}
