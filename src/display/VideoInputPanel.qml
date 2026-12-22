import QtQuick 2.15

Rectangle {
    id: panel
    objectName: "inputPanel"
    property string selectedSource: videoSession.source
    property bool confirmBootSwitch: false
    onVisibleChanged: confirmBootSwitch = false
    property alias endpointText: address.text
    width: 570
    readonly property real availableHeight: parent ? Math.max(160, parent.height - y - 16) : 600
    height: Math.min(content.height + 36, availableHeight)
    radius: 12
    color: "#172532"
    border.color: "#426071"
    MouseArea { anchors.fill: parent }
    function refresh() {
        selectedSource = videoSession.source
        address.text = videoSession.input.endpoint
    }
    Flickable {
        objectName: "inputScroll"
        anchors.fill: parent
        anchors.margins: 18
        contentWidth: width
        contentHeight: content.height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: content
            width: parent.width
            spacing: 12
            Text { text: "输入与网络拉流"; color: "#eef5f5"; font.pixelSize: 18 }
            Row {
                spacing: 8
                Repeater {
                    model: ["IMX415 摄像头", "校准测试源", "网络视频"]
                    VideoButton {
                        width: 172; height: 34
                        label: modelData
                        selected: panel.selectedSource === ["camera", "test", "network"][index]
                        enabled: !videoSession.input.busy
                        onClicked: panel.selectedSource = ["camera", "test", "network"][index]
                    }
                }
            }
            Text {
                text: "SRT / MPEG-TS · H.265 + AAC"
                color: "#89a4b7"; font.pixelSize: 12
            }
            Column {
                visible: panel.selectedSource === "camera"
                width: parent.width
                spacing: 8
                Text {
                    text: "实际采集：" + videoSession.captureResolution
                    color: "#b7d6d5"; font.pixelSize: 13
                }
                Column {
                    visible: videoSession.cameraBootMode.length > 0
                    spacing: 6
                    Text {
                        color: "#b7d6d5"
                        text: videoSession.cameraBootMode === "hdr2" ? "当前启动模式：HDR2 · 4K30" : "当前启动模式：线性"
                    }
                    VideoButton {
                        width: 300; height: 34
                        enabled: videoSession.cameraProfileEditable && !videoSession.eventRecording.enabled
                            && !videoSession.recording.active && !videoSession.publisher.active
                        label: panel.confirmBootSwitch ? "确认切换并重启开发板"
                             : (videoSession.cameraBootMode === "hdr2" ? "切换到线性模式…" : "切换到 HDR2 模式…")
                        onClicked: {
                            if (panel.confirmBootSwitch) videoSession.switchCameraBootMode()
                            panel.confirmBootSwitch = !panel.confirmBootSwitch
                        }
                    }
                    VideoButton {
                        visible: panel.confirmBootSwitch
                        width: 100; height: 32; label: "取消"
                        onClicked: panel.confirmBootSwitch = false
                    }
                    Text {
                        color: "#b7d6d5"; font.pixelSize: 12
                        text: videoSession.bootSwitchNotice || "先停止预览、录像和推流，再切换；切换时保持供电。"
                    }
                }
                Flow {
                    visible: videoSession.cameraBootMode !== "hdr2"
                    width: parent.width
                    spacing: 8
                    Repeater {
                        model: ["720p", "1080p", "4k", "1080p60", "4k30", "4k60"]
                        VideoButton {
                            objectName: "cameraProfile-" + modelData
                            width: 172; height: 34
                            label: ["720p · 30 fps", "1080p · 30 fps", "4K · 15 fps",
                                "作业 · 1080p60", "4K · 30 fps", "调试 · 4K60"][index]
                            selected: videoSession.cameraProfile === modelData
                            enabled: videoSession.cameraProfileEditable
                            onClicked: videoSession.selectCameraProfile(modelData)
                        }
                    }
                }
                Text {
                    width: parent.width; wrapMode: Text.Wrap
                    text: "先停止预览再切换画质；点击下方保存后，下次启动恢复。录像保留采集分辨率，屏幕预览单独适配；档位帧率不等于显示帧率。作业1080p60支持推流/录像时持续检测，目标30 FPS；4K60编码时暂停检测。当前小屏使用720p HDMI输出。"
                    color: "#708b9d"; font.pixelSize: 11
                }
                Text {
                    visible: videoSession.preferences.enabled &&
                        videoSession.cameraProfile !== videoSession.preferences.values.camera_profile
                    text: "当前画质选择尚未保存"
                    color: "#f6c78d"; font.pixelSize: 12
                }
            }
            Rectangle {
                width: parent.width; height: 42; radius: 6
                color: "#0d1721"; border.color: address.activeFocus ? "#87dfca" : "#354b5b"
                opacity: panel.selectedSource === "network" ? 1 : 0.45
                clip: true
                Text {
                    anchors.left: parent.left; anchors.leftMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    visible: address.text.length === 0
                    text: "srt://主机:端口?mode=caller"; color: "#637f93"; font.pixelSize: 13
                }
                TextInput {
                    id: address
                    objectName: "streamAddress"
                    anchors.fill: parent; anchors.margins: 10
                    color: "#e5eef4"; font.pixelSize: 13
                    maximumLength: 1024; selectByMouse: true
                    enabled: panel.selectedSource === "network" && !videoSession.input.busy
                    inputMethodHints: Qt.ImhUrlCharactersOnly | Qt.ImhNoPredictiveText
                }
            }
            Text {
                width: parent.width; wrapMode: Text.Wrap; textFormat: Text.PlainText
                text: videoSession.input.detail; color: "#a8c3ce"; font.pixelSize: 12
            }
            Text {
                width: parent.width; wrapMode: Text.Wrap
                text: "推流、录像或抓拍期间不能切换。应用后自动启动；连接失败会恢复原输入。参数仅在点击保存后写入本机，连接地址也会保存；任务开关不保存。"
                color: "#708b9d"; font.pixelSize: 11
            }
            VideoButton {
                width: 180; height: 30; label: "保存当前已应用配置"
                enabled: videoSession.preferences.enabled && !videoSession.preferences.busy && !videoSession.input.busy
                onClicked: videoSession.savePreferences(videoSession.preferences.values.publish_url,
                    videoSession.preferences.values.bitrate, videoSession.preferences.values.gop)
            }
            Text {
                width: parent.width; text: videoSession.preferences.detail
                color: "#8aa4b6"; wrapMode: Text.Wrap; font.pixelSize: 11; textFormat: Text.PlainText
            }
            Row {
                spacing: 10
                VideoButton {
                    objectName: "applyInput"
                    width: 150; height: 34; primary: true
                    label: videoSession.input.busy ? "正在切换…" : "应用并启动"
                    enabled: !videoSession.publisher.active && !videoSession.input.busy && !videoSession.recording.active && !videoSession.snapshot.active
                    onClicked: videoSession.input.apply(panel.selectedSource, address.text)
                }
                VideoButton {
                    width: 86; height: 34; label: "关闭"
                    onClicked: panel.visible = false
                }
            }
        }
    }
}
