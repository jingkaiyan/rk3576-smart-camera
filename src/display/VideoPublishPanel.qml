import QtQuick 2.15

Rectangle {
    id: panel
    objectName: "publishPanel"
    property int bitrate: videoSession.preferences.values.bitrate
    property int gop: videoSession.preferences.values.gop
    property bool microphone: false
    readonly property bool externallyManaged: videoSession.publisher.externallyManaged
    readonly property bool encodingLocked: videoSession.recording.active && videoSession.recording.sharedVideoEncoding
    readonly property int runtimeBitrate: encodingLocked ? videoSession.recording.encodingBitrate
        : videoSession.publisher.active ? videoSession.publisher.encodingBitrate : panel.bitrate
    readonly property int runtimeGop: encodingLocked ? videoSession.recording.encodingGop
        : videoSession.publisher.active ? videoSession.publisher.encodingGop : panel.gop
    width: 570
    readonly property real availableHeight: parent ? Math.max(160, parent.height - y - 16) : 600
    height: Math.min(content.height + 36, availableHeight)
    radius: 12
    color: "#172532"
    border.color: "#426071"
    MouseArea { anchors.fill: parent }
    Flickable {
        objectName: "publishScroll"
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
            Text { text: panel.externallyManaged ? "推流由后台服务管理" : "实时推流 · H.265 / AAC"; color: "#eef5f5"; font.pixelSize: 18 }
            Text { text: panel.externallyManaged ? "本地画面和检测持续运行，推流连接由后台维护"
                : "SRT / MPEG-TS · 参数在下次启动生效"; color: "#89a4b7"; font.pixelSize: 12 }
            Rectangle {
                width: parent.width; height: 42; radius: 6; clip: true
                color: "#0d1721"; border.color: address.activeFocus ? "#87dfca" : "#354b5b"
                Text {
                    anchors.left: parent.left; anchors.leftMargin: 10; anchors.verticalCenter: parent.verticalCenter
                    visible: address.text.length === 0
                    text: "srt://主机:端口?mode=caller"
                    color: "#637f93"; font.pixelSize: 12
                }
                TextInput {
                    id: address
                    text: videoSession.preferences.values.publish_url
                    objectName: "publishAddress"
                    anchors.fill: parent; anchors.margins: 10
                    color: "#e5eef4"; font.pixelSize: 13
                    maximumLength: 1024; selectByMouse: true
                    enabled: !panel.externallyManaged && !videoSession.publisher.active
                    inputMethodHints: Qt.ImhUrlCharactersOnly | Qt.ImhNoPredictiveText
                }
            }
            Text {
                visible: panel.encodingLocked || videoSession.publisher.active
                text: (panel.encodingLocked ? "录像共享编码 · " : "当前推流 · ")
                    + (panel.runtimeBitrate / 1000000).toFixed(2) + " Mbps / GOP " + panel.runtimeGop
                color: "#87dfca"; font.pixelSize: 12
            }
            Row {
                spacing: 8
                Text { text: "码率"; width: 46; color: "#89a4b7"; font.pixelSize: 12; anchors.verticalCenter: parent.verticalCenter }
                Repeater {
                    model: [1000000, 2500000, 4000000, 8000000, 12000000, 20000000]
                    VideoButton {
                        width: 72; height: 30; label: (modelData / 1000000) + " Mbps"
                        selected: panel.runtimeBitrate === modelData
                        enabled: !panel.externallyManaged && !videoSession.publisher.active && !panel.encodingLocked
                        onClicked: panel.bitrate = modelData
                    }
                }
            }
            Row {
                spacing: 8
                Text { text: "GOP"; width: 46; color: "#89a4b7"; font.pixelSize: 12; anchors.verticalCenter: parent.verticalCenter }
                Repeater {
                    model: [15, 30, 60]
                    VideoButton {
                        width: 130; height: 30; label: modelData + " 帧"
                        selected: panel.runtimeGop === modelData
                        enabled: !panel.externallyManaged && !videoSession.publisher.active && !panel.encodingLocked
                        onClicked: panel.gop = modelData
                    }
                }
            }
            VideoButton {
                width: 270; height: 30
                label: panel.microphone ? "MIC 开启 · 将采集声音" : "静音音轨 · 点击开启 MIC"
                selected: panel.microphone
                enabled: !panel.externallyManaged && !videoSession.publisher.active && videoSession.source === "camera"
                onClicked: panel.microphone = !panel.microphone
            }
            Text {
                width: parent.width; wrapMode: Text.Wrap; textFormat: Text.PlainText
                text: panel.externallyManaged ? "共享相机 · 后台上行模式"
                    : videoSession.publisher.phase + " · " + videoSession.publisher.detail
                color: videoSession.publisher.phase === "Error" ? "#eea48e" : "#a8c3ce"; font.pixelSize: 12
            }
            Text {
                visible: !panel.externallyManaged
                text: "视频 " + videoSession.publisher.videoBuffers + " 帧 / 音频 " + videoSession.publisher.audioBuffers + " 包"
                color: "#89a4b7"; font.pixelSize: 12
            }
            Text {
                width: parent.width; wrapMode: Text.Wrap; font.pixelSize: 11; color: "#708b9d"
                text: "需先启动本地预览。720p/30、1080p/30、1080p/60 可同时录像与推流，60fps共用H.265码率与GOP；先录像时自动匹配共享参数，不能单独修改。其他画质分别运行。停止任一任务不影响另一任务；任务运行时不能切换输入。网络故障有限重试，可随时停止。MIC 开关不保存。"
            }
            VideoButton {
                width: 200; height: 30; label: videoSession.preferences.busy ? "正在保存…" : "保存当前参数与连接地址"
                enabled: !panel.externallyManaged && videoSession.preferences.enabled && !videoSession.preferences.busy && !videoSession.input.busy && !panel.encodingLocked
                onClicked: videoSession.savePreferences(address.text, panel.bitrate, panel.gop)
            }
            Text {
                width: parent.width; text: videoSession.preferences.detail
                color: "#8aa4b6"; wrapMode: Text.Wrap; font.pixelSize: 11; textFormat: Text.PlainText
            }
            Row {
                spacing: 10
                VideoButton {
                    objectName: "startPublish"
                    width: 150; height: 34; primary: true
                    label: videoSession.publisher.active ? "停止推流" : "开始推流"
                    enabled: !panel.externallyManaged && videoSession.publisher.phase !== "Stopping" && (videoSession.publisher.active ||
                        (videoSession.phase === "Playing" && videoSession.source !== "network" && !videoSession.input.busy && (!videoSession.recording.active || videoSession.concurrentEncodingAllowed)))
                    onClicked: videoSession.publisher.active ? videoSession.interaction.request("PublishingStop")
                        : videoSession.interaction.requestPublishing(address.text, panel.runtimeBitrate, panel.runtimeGop, panel.microphone)
                }
                VideoButton { width: 86; height: 34; label: "关闭"; onClicked: panel.visible = false }
            }
        }
    }
}
