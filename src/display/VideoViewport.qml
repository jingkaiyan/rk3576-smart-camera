import QtQuick 2.15
import org.freedesktop.gstreamer.GLVideoItem 1.0

Item {
    id: viewport
    property int mode: 1 // 0: original; 1: adjusted; 2: split comparison
    property real brightness: 0
    property real contrast: 1
    property real saturation: 1
    property real sharpness: 0
    property real splitPosition: 0.5
    property bool gridEnabled: false
    property bool roiSelecting: false
    // Neutral/original video can use the GstGL texture directly, without an FBO pass.
    readonly property bool effectNeeded: !videoSession.directDisplay && mode !== 0 && (Math.abs(brightness) > 0.0001
        || Math.abs(contrast - 1) > 0.0001 || Math.abs(saturation - 1) > 0.0001
        || Math.abs(sharpness) > 0.0001)
    property alias shaderStatus: effect.status
    property alias shaderLog: effect.log
    readonly property bool shaderCompiled: effect.status === ShaderEffect.Compiled
    clip: true

    Rectangle { anchors.fill: parent; color: videoSession.directDisplay ? "transparent" : "#050b10" }
    Item {
        id: sourceLayer
        visible: !videoSession.directDisplay
        anchors.fill: parent
        Item {
            anchors.centerIn: parent
            width: videoSession.rotation % 180 === 0 ? parent.width : parent.height
            height: videoSession.rotation % 180 === 0 ? parent.height : parent.width
            rotation: videoSession.rotation
            Loader {
                anchors.fill: parent
                // Keep one stable item across camera/texture/network switches.
                active: true
                sourceComponent: Component {
                    GstGLVideoItem {
                        id: videoSurface
                        objectName: "videoSurface"
                        anchors.fill: parent
                        transform: Scale {
                            origin.x: videoSurface.width / 2
                            xScale: videoSession.mirrored ? -1 : 1
                        }
                    }
                }
            }
        }
    }
    // Scanout uses the unrotated viewport; texture effects use the item above.
    Item {
        objectName: "drmGeometry"
        anchors.fill: parent
        visible: false
    }
    ShaderEffectSource {
        id: sourceTexture
        sourceItem: viewport.effectNeeded ? sourceLayer : null
        anchors.fill: parent
        textureSize: Qt.size(Math.max(1, Math.round(width)), Math.max(1, Math.round(height)))
        hideSource: viewport.effectNeeded
        visible: false
        live: viewport.effectNeeded
        smooth: true
    }
    ShaderEffect {
        id: effect
        visible: viewport.effectNeeded
        anchors.fill: parent
        property variant source: sourceTexture
        property real brightness: viewport.brightness
        property real contrast: viewport.contrast
        property real saturation: viewport.saturation
        property real sharpness: viewport.sharpness
        property real effectMode: viewport.mode
        property real splitPosition: viewport.splitPosition
        property vector2d texelSize: Qt.vector2d(1 / Math.max(1, width), 1 / Math.max(1, height))
        fragmentShader: "qrc:/qt_video_effect.frag"
    }
    Item {
        anchors.centerIn: parent
        width: rotation % 180 === 0 ? parent.width : parent.height
        height: rotation % 180 === 0 ? parent.height : parent.width
        rotation: videoSession.directDisplay ? 0 : videoSession.rotation
        DetectionOverlay {
            id: detectionOverlay
            objectName: "detectionOverlay"
            anchors.fill: parent
            boxes: videoSession.detections
            showMotionDebug: videoSession.motionDebug
            region: videoSession.roi
            aspectRatio: videoSession.videoAspect
            visible: videoSession.phase === "Playing"
            selecting: visible && viewport.roiSelecting
            onVisibleChanged: if (!visible) viewport.roiSelecting = false
            pictureRect: {
                if (!videoSession.directDisplay)
                    return Qt.rect(0, 0, 0, 0)
                var actual = videoSession.displayRect
                var origin = mapFromItem(null, actual.x, actual.y)
                return Qt.rect(origin.x, origin.y, actual.width, actual.height)
            }
            onRegionSelected: function(x, y, w, h) {
                if (videoSession.configureRoi(x, y, w, h)) {
                    if (!videoSession.roi.enabled)
                        videoSession.toggleRoi()
                    viewport.roiSelecting = false
                }
            }
            transform: Scale {
                origin.x: detectionOverlay.width / 2
                xScale: !videoSession.directDisplay && videoSession.mirrored ? -1 : 1
            }
        }
    }
    Item {
        anchors.fill: parent
        visible: viewport.gridEnabled
        Repeater {
            model: 2
            Rectangle {
                x: parent.width * (index + 1) / 3
                width: 1
                height: parent.height
                color: "#46ffffff"
            }
        }
        Repeater {
            model: 2
            Rectangle {
                y: parent.height * (index + 1) / 3
                width: parent.width
                height: 1
                color: "#46ffffff"
            }
        }
    }
    Item {
        x: viewport.width * viewport.splitPosition
        height: parent.height
        visible: !videoSession.directDisplay && viewport.mode === 2
        Rectangle { width: 1; height: parent.height; color: "#d0f2e7" }
        Rectangle {
            x: -14
            anchors.verticalCenter: parent.verticalCenter
            width: 28
            height: 38
            radius: 7
            color: "#dcefe8"
            Text { anchors.centerIn: parent; text: "‹ ›"; color: "#1a3330"; font.pixelSize: 17 }
        }
        MouseArea {
            x: -20
            width: 40
            height: parent.height
            cursorShape: Qt.SplitHCursor
            onPositionChanged: {
                if (pressed) {
                    var position = mapToItem(viewport, mouse.x, mouse.y)
                    viewport.splitPosition = Math.max(0.08, Math.min(0.92, position.x / viewport.width))
                }
            }
        }
    }
    Row {
        x: 16
        y: 16
        spacing: 6
        Rectangle {
            width: 8
            height: 8
            radius: 4
            anchors.verticalCenter: parent.verticalCenter
            color: videoSession.phase === "Playing" ? "#7de4bc" : "#758492"
        }
        Text {
            text: videoSession.phase === "Playing" ? "LIVE VIEW" : "STANDBY"
            font.pixelSize: 10
            font.letterSpacing: 1.5
            color: "#dbe7ef"
        }
    }
    Text {
        anchors.top: parent.top
        anchors.topMargin: 16
        anchors.right: parent.right
        anchors.rightMargin: 16
        text: videoSession.directDisplay ? "DRM DIRECT" : viewport.mode === 2 ? "ORIGINAL  /  PROCESSED" : viewport.mode === 0 ? "ORIGINAL" : "GPU PROCESSING"
        font.pixelSize: 10
        font.letterSpacing: 1
        color: "#adbac8"
    }
    Rectangle {
        anchors.centerIn: parent
        width: Math.min(320, parent.width - 48)
        height: 86
        radius: 10
        color: "#e61a2631"
        border.color: "#364450"
        visible: videoSession.phase !== "Playing"
        Column {
            anchors.centerIn: parent
            width: parent.width - 24
            spacing: 9
            Text {
                width: parent.width
                text: videoSession.phase === "Idle" ? "等待视频输入" : videoSession.phase
                color: "#edf2f6"
                font.pixelSize: 17
                horizontalAlignment: Text.AlignHCenter
            }
            Text {
                width: parent.width
                text: videoSession.phase === "Idle" ? "启动预览，进入图像工作台" : videoSession.detail
                textFormat: Text.PlainText
                color: "#95a5b5"
                font.pixelSize: 11
                elide: Text.ElideRight
                horizontalAlignment: Text.AlignHCenter
            }
        }
    }
}
