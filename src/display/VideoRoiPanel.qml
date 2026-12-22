import QtQuick 2.15

Column {
    id: panel
    spacing: 6
    property string errorText: ""
    readonly property string appliedRegion:
        [videoSession.roi.x, videoSession.roi.y, videoSession.roi.w, videoSession.roi.h].join(",")
    property bool controlsReady: false
    Component.onCompleted: controlsReady = true
    onAppliedRegionChanged: if (controlsReady) {
        leftControl.value = videoSession.roi.x
        topControl.value = videoSession.roi.y
        widthControl.value = videoSession.roi.w
        heightControl.value = videoSession.roi.h
        errorText = ""
    }
    readonly property var labels: ({Disabled: "区域事件关闭", Waiting: "等待新鲜检测结果",
        Clear: "区域无人", Entering: "确认进入中…", Occupied: "区域有人", Leaving: "确认离开中…"})

    function preset(x, y, w, h) {
        leftControl.value = x
        topControl.value = y
        widthControl.value = w
        heightControl.value = h
        apply()
    }
    function apply() {
        var accepted = videoSession.configureRoi(leftControl.value, topControl.value,
                                                 widthControl.value, heightControl.value)
        errorText = accepted ? "" : "区域超出画面，请减小位置或尺寸。"
    }
    Text { text: "人员关注区域"; color: "#eef3f7"; font.pixelSize: 14 }
    VideoButton {
        width: parent.width; height: 30
        label: videoSession.roi.enabled ? "关闭区域事件" : "开启区域事件"
        selected: videoSession.roi.enabled
        onClicked: videoSession.toggleRoi()
    }
    Text {
        width: parent.width
        text: panel.labels[videoSession.roi.phase] || videoSession.roi.phase
        color: videoSession.roi.occupied ? "#ffb65c" : "#8aa4b6"
        font.pixelSize: 11; wrapMode: Text.Wrap; textFormat: Text.PlainText
    }
    Text {
        text: "进入 " + videoSession.roi.entered + " · 离开 " + videoSession.roi.left
        color: "#8aa4b6"; font.pixelSize: 10
    }
    VideoButton {
        width: parent.width; height: 30
        label: videoSession.roiCapture.enabled ? "关闭进入抓拍" : "开启进入抓拍"
        selected: videoSession.roiCapture.enabled
        enabled: videoSession.roiCapture.enabled || (videoSession.roi.enabled && videoSession.detecting
            && videoSession.phase === "Playing" && !videoSession.input.busy)
        onClicked: videoSession.toggleRoiCapture()
    }
    Text {
        width: parent.width; text: videoSession.roiCapture.detail
        color: "#8aa4b6"; font.pixelSize: 10; wrapMode: Text.Wrap; textFormat: Text.PlainText
    }
    Column {
        width: parent.width; spacing: 4; visible: videoSession.roi.enabled
        Row {
            spacing: 4
            VideoButton { width: (panel.width - 8) / 3; height: 28; label: "居中"; onClicked: panel.preset(.2, .15, .6, .7) }
            VideoButton { width: (panel.width - 8) / 3; height: 28; label: "左半"; onClicked: panel.preset(0, 0, .5, 1) }
            VideoButton { width: (panel.width - 8) / 3; height: 28; label: "全画面"; onClicked: panel.preset(0, 0, 1, 1) }
        }
        VideoSlider { id: leftControl; width: parent.width; label: "左边距"; maximum: .95; value: videoSession.roi.x; neutral: .2 }
        VideoSlider { id: topControl; width: parent.width; label: "上边距"; maximum: .95; value: videoSession.roi.y; neutral: .15 }
        VideoSlider { id: widthControl; width: parent.width; label: "区域宽度"; minimum: .05; value: videoSession.roi.w; neutral: .6 }
        VideoSlider { id: heightControl; width: parent.width; label: "区域高度"; minimum: .05; value: videoSession.roi.h; neutral: .7 }
        VideoButton { width: parent.width; height: 28; label: "应用区域"; onClicked: panel.apply() }
        Text { width: parent.width; text: panel.errorText; color: "#eea48e"; font.pixelSize: 10; wrapMode: Text.Wrap; textFormat: Text.PlainText }
        Text {
            width: parent.width; text: "也可在预览上拖拽框选。人员框中心进入才计入，需要开启 NPU 检测。"
            color: "#718797"; font.pixelSize: 10; wrapMode: Text.Wrap
        }
    }
    VideoButton {
        width: parent.width; height: 30; label: "保存已应用配置"
        enabled: videoSession.preferences.enabled && !videoSession.preferences.busy && !videoSession.input.busy
        onClicked: videoSession.savePreferences(videoSession.preferences.values.publish_url,
            videoSession.preferences.values.bitrate, videoSession.preferences.values.gop)
    }
    Text {
        width: parent.width; text: videoSession.preferences.detail
        color: "#8aa4b6"; font.pixelSize: 10; wrapMode: Text.Wrap; textFormat: Text.PlainText
    }
    VideoButton {
        objectName: "motionDebugButton"
        width: parent.width; height: 30
        label: videoSession.motionDebug ? "关闭运动调试框" : "显示运动调试框"
        selected: videoSession.motionDebug
        onClicked: videoSession.motionDebug = !videoSession.motionDebug
    }
    Text {
        width: parent.width; text: "运动提示始终保留，调试框默认隐藏。"
        color: "#718797"; font.pixelSize: 10; wrapMode: Text.Wrap
    }
    Text { text: "本地事件记录"; color: "#eef3f7"; font.pixelSize: 13 }
    Text {
        width: parent.width; text: videoSession.eventLog.detail
        color: "#8aa4b6"; font.pixelSize: 10; wrapMode: Text.Wrap; textFormat: Text.PlainText
    }
    Repeater {
        model: videoSession.eventLog.events
        Text {
            readonly property var names: ({roi_enter:"进入", roi_leave:"离开", capture_requested:"请求抓拍",
                capture_saved:"图片已保存", capture_failed:"抓拍失败", capture_skipped:"跳过抓拍"})
            width: panel.width
            text: modelData.time + " · " + (names[modelData.kind] || modelData.kind)
            color: modelData.kind === "capture_failed" ? "#eea48e" : "#8aa4b6"
            font.pixelSize: 10; wrapMode: Text.Wrap; textFormat: Text.PlainText
        }
    }

}
