import QtQuick 2.15

Rectangle {
    id: inspector
    objectName: "renderControls"
    property int mode: 1
    readonly property int preset: {
        function near(a, b) { return Math.abs(a - b) < 0.0001 }
        if (near(brightness, 0) && near(contrast, 1) && near(sharpness, 0)) {
            if (near(saturation, 1)) return 0
            if (near(saturation, 0)) return 2
        }
        if (near(brightness, 0.025) && near(contrast, 1.12)
                && near(saturation, 1.1) && near(sharpness, 0.15)) return 1
        return -1
    }
    property bool gridEnabled: false
    property alias brightness: brightnessControl.value
    property alias contrast: contrastControl.value
    property alias saturation: saturationControl.value
    property alias sharpness: sharpnessControl.value
    radius: 12
    color: "#17212b"
    border.color: "#2a3642"

    function applyPreset(index) {
        brightness = index === 1 ? 0.025 : 0
        contrast = index === 1 ? 1.12 : 1
        saturation = index === 2 ? 0 : index === 1 ? 1.1 : 1
        sharpness = index === 1 ? 0.15 : 0
    }

    Flickable {
        anchors.fill: parent
        anchors.margins: 18
        contentHeight: content.height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: content
            width: parent.width
            spacing: 8
            Column {
                spacing: 6
                Text { text: "图像调节"; color: "#eef3f7"; font.pixelSize: 17; font.weight: Font.DemiBold }
                Text { text: "REALTIME COLOR PIPELINE"; color: "#708797"; font.pixelSize: 9; font.letterSpacing: 1.2 }
            }
            Rectangle { width: parent.width; height: 1; color: "#2c3742" }
            Column {
                width: parent.width
                spacing: 0
                Row {
                    width: parent.width
                    spacing: 5
                    Repeater {
                        model: ["原始", "调色", "对比"]
                        VideoButton {
                            width: (content.width - 10) / 3
                            height: 32
                            label: modelData
                            selected: inspector.mode === index
                            onClicked: inspector.mode = index
                        }
                    }
                }
            }
            Column {
                width: parent.width
                spacing: 0
                Row {
                    width: parent.width
                    spacing: 5
                    Repeater {
                        model: ["自然", "通透", "黑白"]
                        VideoButton {
                            width: (content.width - 10) / 3
                            height: 30
                            label: modelData
                            selected: inspector.preset === index
                            onClicked: inspector.applyPreset(index)
                        }
                    }
                }
            }
            Rectangle { width: parent.width; height: 1; color: "#2c3742" }
            Column {
                width: parent.width
                spacing: 2
                VideoSlider {
                    id: brightnessControl
                    width: parent.width
                    label: "亮度"
                    minimum: -0.3
                    maximum: 0.3
                    value: 0
                    neutral: 0
                    displayValue: (value > 0 ? "+" : "") + Math.round(value * 100)
                }
                VideoSlider {
                    id: contrastControl
                    width: parent.width
                    label: "对比度"
                    minimum: 0.5
                    maximum: 1.8
                    value: 1
                    neutral: 1
                }
                VideoSlider {
                    id: saturationControl
                    width: parent.width
                    label: "饱和度"
                    minimum: 0
                    maximum: 2
                    value: 1
                    neutral: 1
                }
                VideoSlider {
                    id: sharpnessControl
                    width: parent.width
                    label: "细节增强"
                    minimum: 0
                    maximum: 0.5
                    value: 0
                    neutral: 0
                }
            }
            VideoButton {
                width: parent.width
                height: 32
                label: inspector.gridEnabled ? "关闭构图辅助线" : "开启构图辅助线"
                selected: inspector.gridEnabled
                onClicked: inspector.gridEnabled = !inspector.gridEnabled
            }
            VideoRoiPanel { width: parent.width }
            Text {
                width: parent.width
                text: "调节仅影响预览，不改 ISP，也不写入录像。双击滑杆可复位。"
                wrapMode: Text.Wrap
                color: "#718797"
                font.pixelSize: 10
                lineHeight: 1.4
            }
        }
    }
}
