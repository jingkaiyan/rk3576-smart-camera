import QtQuick 2.15
import QtQuick.Window 2.15
import org.freedesktop.gstreamer.GLVideoItem 1.0

Window {
    id: window
    objectName: "visionWorkbench"
    visible: true
    visibility: Window.FullScreen
    width: 1024
    height: 600
    minimumWidth: 840
    minimumHeight: 480
    color: videoSession.directDisplay ? "transparent" : "#0d151e"
    Item {
        anchors.fill: parent
        z: -1
        visible: videoSession.directDisplay
        objectName: "drmBackdrop"
        readonly property rect hole: window.running ? videoSession.displayRect : Qt.rect(0, 0, 0, 0)
        Rectangle { width: parent.width; height: parent.hole.y; color: "#0d151e" }
        Rectangle { y: parent.hole.y + parent.hole.height; width: parent.width; height: parent.height - y; color: "#0d151e" }
        Rectangle { y: parent.hole.y; width: parent.hole.x; height: parent.hole.height; color: "#0d151e" }
        Rectangle { x: parent.hole.x + parent.hole.width; y: parent.hole.y; width: parent.width - x; height: parent.hole.height; color: "#0d151e" }
    }
    title: "RK VISION · 图像工作台"
    property bool running: videoSession.phase === "Playing"
    property bool active: running || videoSession.phase === "Starting" || videoSession.phase === "Recovering"
    property bool recordingsOpen: false
    property bool eventRecordingsOpen: false
    property string eventKind: ""
    property bool eventRecentOnly: false
    function eventKindLabel(kind) {
        switch (kind) {
        case "person": return "人形"
        case "motion": return "运动"
        case "manual": return "标记"
        default: return "全部"
        }
    }
    function eventPhaseLabel(phase) {
        switch (phase) {
        case "Starting": return "准备中"
        case "Buffering": return "预录中"
        case "Recording": return "延录中"
        case "Saving": return "保存中"
        case "Error": return "保存失败"
        default: return "已关闭"
        }
    }
    property bool recordingExportOpen: false
    property string exportArtifact: ""
    property bool recordingPlaybackOpen: false
    function openRecording(name) {
        recordingPlaybackOpen = true
        videoSession.playRecording(name)
    }
    Rectangle {
        anchors.fill: parent; z: 200
        visible: window.recordingPlaybackOpen
        color: "#0d151e"
        MouseArea { anchors.fill: parent }
        Text {
            x: 24; y: 18; width: parent.width - 350
            text: "录像回放 · " + videoSession.recording.playback.artifact
            textFormat: Text.PlainText; elide: Text.ElideMiddle
            color: "#dce7ed"; font.pixelSize: 17
        }
        Row {
            anchors.right: parent.right; anchors.top: parent.top
            anchors.margins: 20; spacing: 10
            VideoButton {
                objectName: "stopRecordingPlaybackButton"
                width: 82; height: 32; label: "停止回放"
                enabled: videoSession.recording.playback.active
                onClicked: videoSession.recording.playback.stop()
            }
            VideoButton {
                objectName: "closeRecordingPlaybackButton"
                width: 82; height: 32; label: "返回目录"
                onClicked: {
                    videoSession.recording.playback.stop()
                    window.recordingPlaybackOpen = false
                }
            }
        }
        Rectangle {
            x: 24; y: 68; width: parent.width - 48; height: parent.height - 154
            color: "#050b10"
            GstGLVideoItem {
                objectName: "recordingPlaybackSurface"
                anchors.fill: parent
                visible: videoSession.recording.playback.active
            }
            Text {
                anchors.centerIn: parent
                visible: videoSession.recording.playback.phase !== "Playing"
                text: videoSession.recording.playback.detail
                color: "#8ca3b4"; font.pixelSize: 16
            }
        }
        Rectangle {
            x: 24; anchors.bottom: parent.bottom; anchors.bottomMargin: 65
            width: parent.width - 48; height: 4; color: "#283845"
            Rectangle {
                height: parent.height; color: "#86cbb8"
                width: videoSession.recording.playback.durationMs > 0
                    ? parent.width * Math.min(1, videoSession.recording.playback.positionMs
                                               / videoSession.recording.playback.durationMs) : 0
            }
        }
        Text {
            objectName: "recordingPlaybackStatus"
            x: 24; anchors.bottom: parent.bottom; anchors.bottomMargin: 26
            text: videoSession.recording.playback.detail + "  ·  "
                + (videoSession.recording.playback.positionMs / 1000).toFixed(1) + " / "
                + (videoSession.recording.playback.durationMs / 1000).toFixed(1) + " 秒"
            color: "#8ca3b4"; font.pixelSize: 13
        }
    }
    onRecordingsOpenChanged: {
        if (recordingsOpen) videoSession.recording.refresh_recordings()
    }
    Rectangle {
        objectName: "recordingExportPanel"
        anchors.fill: parent; z: 190
        visible: window.recordingExportOpen; color: "#b0050b10"
        onVisibleChanged: if (visible) exportDirectoryField.text = videoSession.recording.exporter.directory
        MouseArea { anchors.fill: parent }
        Rectangle {
            anchors.centerIn: parent; width: Math.min(760, parent.width - 64); height: 350
            radius: 10; color: "#16222d"; border.color: "#385667"
            Text {
                x: 24; y: 18; text: "导出录像"; color: "#dce7ed"; font.pixelSize: 22
            }
            Text {
                x: 24; y: 54; width: parent.width - 48
                text: window.exportArtifact; textFormat: Text.PlainText
                elide: Text.ElideMiddle; color: "#8ca3b4"; font.pixelSize: 13
            }
            Text {
                x: 24; y: 88; text: "目标目录（开发板本地或已挂载存储）"
                color: "#8ca3b4"; font.pixelSize: 13
            }
            Rectangle {
                x: 24; y: 114; width: parent.width - 48; height: 38
                color: "#0d151e"; border.color: "#385667"; radius: 5
                TextInput {
                    id: exportDirectoryField
                    objectName: "recordingExportDirectory"
                    anchors.fill: parent; anchors.margins: 10
                    color: "#dce7ed"; font.pixelSize: 14; selectByMouse: true
                    readOnly: videoSession.recording.exporter.active; clip: true
                }
            }
            Text {
                objectName: "recordingExportStatus"
                x: 24; y: 172; width: parent.width - 48
                text: videoSession.recording.exporter.artifact === window.exportArtifact
                    ? videoSession.recording.exporter.detail : "保留原文件名，不覆盖同名文件；请选择目录并开始导出"
                color: videoSession.recording.exporter.phase === "Failed" || videoSession.recording.exporter.phase === "Uncertain"
                    ? "#eea48e" : "#86cbb8"
                font.pixelSize: 13; wrapMode: Text.Wrap
            }
            Rectangle {
                x: 24; y: 212; width: parent.width - 48; height: 5; color: "#283845"
                Rectangle {
                    height: parent.height; color: "#86cbb8"
                    width: videoSession.recording.exporter.artifact === window.exportArtifact
                        ? parent.width * videoSession.recording.exporter.progress : 0
                }
            }
            Text {
                x: 24; y: 234; width: parent.width - 48; height: 40
                text: videoSession.recording.exporter.artifact === window.exportArtifact
                    ? videoSession.recording.exporter.target : ""
                textFormat: Text.PlainText; color: "#7d93a5"; font.pixelSize: 11; wrapMode: Text.WrapAnywhere
            }
            Row {
                anchors.right: parent.right; anchors.bottom: parent.bottom
                anchors.margins: 24; spacing: 12
                VideoButton {
                    objectName: "startRecordingExportButton"
                    width: 92; height: 34; label: "开始导出"
                    enabled: !videoSession.recording.exporter.active && exportDirectoryField.text.length > 0
                    onClicked: videoSession.exportRecording(window.exportArtifact, exportDirectoryField.text)
                }
                VideoButton {
                    objectName: "cancelRecordingExportButton"
                    width: 92; height: 34; label: "取消导出"
                    enabled: videoSession.recording.exporter.active && videoSession.recording.exporter.phase !== "Publishing"
                    onClicked: videoSession.recording.exporter.cancel()
                }
                VideoButton {
                    objectName: "closeRecordingExportButton"
                    width: 92; height: 34; label: "返回目录"
                    enabled: !videoSession.recording.exporter.active
                    onClicked: window.recordingExportOpen = false
                }
            }
        }
    }
    Rectangle {
        objectName: "deleteRecordingConfirmation"
        anchors.fill: parent; z: 180
        visible: videoSession.recording.deleteTarget.length > 0
        color: "#b0050b10"
        focus: visible
        Keys.onEscapePressed: videoSession.recording.cancel_delete()
        MouseArea { anchors.fill: parent }
        Rectangle {
            anchors.centerIn: parent
            width: Math.min(650, parent.width - 64); height: 230
            radius: 10; color: "#16222d"; border.color: "#9c6658"
            Text {
                x: 24; y: 22; text: "确认删除这段录像？"
                color: "#e7c3b9"; font.pixelSize: 21
            }
            Text {
                x: 24; y: 68; width: parent.width - 48
                text: videoSession.recording.deleteTarget; textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere; color: "#dce7ed"; font.pixelSize: 14
            }
            Text {
                x: 24; y: 122; text: "删除后无法恢复。正在使用或身份有变化的文件不会被删除。"
                color: "#eea48e"; font.pixelSize: 12
            }
            Row {
                anchors.right: parent.right; anchors.bottom: parent.bottom
                anchors.margins: 24; spacing: 16
                VideoButton {
                    objectName: "cancelDeleteRecordingButton"
                    width: 88; height: 34; label: "取消"
                    onClicked: videoSession.recording.cancel_delete()
                }
                VideoButton {
                    objectName: "confirmDeleteRecordingButton"
                    width: 88; height: 34; label: "确认删除"
                    onClicked: videoSession.recording.confirm_delete()
                }
            }
        }
    }
    Rectangle {
        id: recordingPolicyPanel
        objectName: "recordingPolicyPanel"
        visible: false; anchors.centerIn: parent; width: 650; height: 390; z: 210
        color: "#16222d"; radius: 12; border.color: "#547080"
        property bool continuous: false
        property bool cleanup: false
        function reload() {
            continuous = videoSession.recording.continuous
            cleanup = videoSession.recording.retentionEnabled
            segmentField.text = String(videoSession.recording.segmentSeconds)
            keepField.text = String(videoSession.recording.retentionFiles)
            ageField.text = String(videoSession.recording.retentionDays)
            policyError.text = ""
        }
        MouseArea { anchors.fill: parent }
        Text { x: 24; y: 20; text: "录像分段与保留策略"; color: "#e3edf4"; font.pixelSize: 22 }
        VideoButton {
            objectName: "continuousRecordingToggle"
            x: 24; y: 65; width: 180; height: 36
            label: recordingPolicyPanel.continuous ? "连续分段：开" : "连续分段：关"
            selected: recordingPolicyPanel.continuous
            onClicked: {
                recordingPolicyPanel.continuous = !recordingPolicyPanel.continuous
                if (!recordingPolicyPanel.continuous) recordingPolicyPanel.cleanup = false
            }
        }
        Text { x: 228; y: 74; text: "每段秒数（1—3600）"; color: "#b6c7d1"; font.pixelSize: 14 }
        Rectangle {
            x: 460; y: 65; width: 156; height: 36; color: "#0d151e"; radius: 5
            TextInput { id: segmentField; objectName: "recordingSegmentSeconds"; anchors.fill: parent; anchors.margins: 8
                color: "white"; font.pixelSize: 16; validator: IntValidator { bottom: 1; top: 3600 } }
        }
        VideoButton {
            objectName: "retentionRecordingToggle"
            x: 24; y: 120; width: 180; height: 36; enabled: recordingPolicyPanel.continuous
            label: recordingPolicyPanel.cleanup ? "授权循环清理：开" : "授权循环清理：关"
            selected: recordingPolicyPanel.cleanup
            onClicked: recordingPolicyPanel.cleanup = !recordingPolicyPanel.cleanup
        }
        Text { x: 228; y: 130; text: "最多文件数（2—1000）"; color: "#b6c7d1"; font.pixelSize: 14 }
        Rectangle {
            x: 460; y: 120; width: 156; height: 36; color: "#0d151e"; radius: 5
            TextInput { id: keepField; objectName: "recordingRetentionFiles"; anchors.fill: parent; anchors.margins: 8
                color: "white"; font.pixelSize: 16; validator: IntValidator { bottom: 2; top: 1000 } }
        }
        Text { x: 24; y: 183; text: "保留天数（0关闭到期清理，最多365）"; color: "#b6c7d1"; font.pixelSize: 14 }
        Rectangle {
            x: 460; y: 175; width: 156; height: 36; color: "#0d151e"; radius: 5
            TextInput { id: ageField; objectName: "recordingRetentionDays"; anchors.fill: parent; anchors.margins: 8
                color: "white"; font.pixelSize: 16; validator: IntValidator { bottom: 0; top: 365 } }
        }
        Text {
            x: 24; y: 230; width: 596; wrapMode: Text.Wrap; font.pixelSize: 14
            color: recordingPolicyPanel.cleanup ? "#eea48e" : "#92ddc3"
            text: recordingPolicyPanel.cleanup
                ? "应用即授权：录像期间按最旧优先删除已登记录像，以满足数量、到期与空间要求。删除无法恢复；正在使用或身份异常的文件不会被强制删除。"
                : "自动清理关闭：保留全部录像，空间不足即停止。连续模式按关键帧切段，每段独立保存；单段模式最长20秒。"
        }
        Text { id: policyError; x: 24; y: 305; color: "#eea48e"; font.pixelSize: 13 }
        VideoButton {
            objectName: "applyRecordingPolicyButton"
            x: 408; y: 334; width: 100; height: 34; label: "应用"
            enabled: !videoSession.recording.active
            onClicked: {
                if (segmentField.acceptableInput && keepField.acceptableInput && ageField.acceptableInput
                    && videoSession.recording.set_recording_policy(recordingPolicyPanel.continuous,
                        Number(segmentField.text), recordingPolicyPanel.cleanup,
                        Number(keepField.text), Number(ageField.text))) recordingPolicyPanel.visible = false
                else policyError.text = "参数不合法或录像正在使用，请检查后重试"
            }
        }
        VideoButton { x: 520; y: 334; width: 100; height: 34; label: "取消"; onClicked: recordingPolicyPanel.visible = false }
    }
    Rectangle {
        objectName: "recordingsPanel"
        anchors.fill: parent
        z: 100
        visible: window.recordingsOpen
        color: "#0d151e"
        MouseArea { anchors.fill: parent } // Keep clicks inside this panel.
        Text {
            x: 24; y: 18
            text: "录像目录"
            color: "#e3edf4"; font.pixelSize: 23
        }
        Row {
            anchors.right: parent.right; anchors.top: parent.top
            anchors.margins: 20; spacing: 12
            VideoButton {
                objectName: "openEventRecordingsButton"
                width: 84; height: 32; label: "事件录像"
                onClicked: { videoSession.refreshEventRecordings(); window.eventRecordingsOpen = true }
            }
            VideoButton {
                objectName: "recordingPolicyButton"
                width: 92; height: 32; label: "分段与保留"
                enabled: !videoSession.recording.active
                onClicked: { recordingPolicyPanel.reload(); recordingPolicyPanel.visible = true }
            }
            VideoButton {
                objectName: "refreshRecordingsButton"
                width: 78; height: 32; label: "刷新"
                enabled: !videoSession.recording.catalogBusy
                onClicked: videoSession.recording.refresh_recordings()
            }
            VideoButton {
                objectName: "closeRecordingsButton"
                width: 78; height: 32; label: "返回"
                onClicked: window.recordingsOpen = false
            }
        }
        Text {
            objectName: "recordingsSummary"
            x: 24; y: 62; width: parent.width - 48
            text: videoSession.recording.catalogStatus + " · 第" + videoSession.recording.catalogPage
                + "页，每页最多20条；向上滑动查看本页记录"
            color: videoSession.recording.catalogNeedsAttention ? "#eea48e" : "#86cbb8"
            font.pixelSize: 13; wrapMode: Text.Wrap
        }
        Text {
            x: 24; y: 86; width: parent.width - 48
            text: videoSession.recording.recordingPolicyStatus
            color: "#8297a8"; font.pixelSize: 12; elide: Text.ElideRight
        }
        ListView {
            id: recordingsList
            objectName: "recordingsList"
            x: 24; y: 108; width: parent.width - 48; height: parent.height - 204
            clip: true; spacing: 8
            model: videoSession.recording.recentRecordings
            onModelChanged: Qt.callLater(function() { recordingsList.positionViewAtBeginning() })
            delegate: Rectangle {
                width: recordingsList.width; height: 78
                radius: 7; color: "#16222d"; border.color: "#283845"
                Text {
                    x: 14; y: 10; width: parent.width - 285
                    text: modelData.artifact; textFormat: Text.PlainText
                    elide: Text.ElideMiddle; color: "#dce7ed"; font.pixelSize: 14
                }
                VideoButton {
                    objectName: "playRecordingButton"
                    property string recordingArtifact: modelData.artifact
                    anchors.right: parent.right; anchors.rightMargin: 14; y: 8
                    width: 72; height: 30; label: "回放"
                    enabled: modelData.status === "Ready" && !videoSession.recording.catalogBusy
                    onClicked: window.openRecording(recordingArtifact)
                }
                VideoButton {
                    objectName: "deleteRecordingButton"
                    property string recordingArtifact: modelData.artifact
                    anchors.right: parent.right; anchors.rightMargin: 94; y: 8
                    width: 72; height: 30; label: "删除"
                    enabled: modelData.status === "Ready" && !videoSession.recording.catalogBusy
                    onClicked: videoSession.recording.request_delete(recordingArtifact)
                }
                VideoButton {
                    objectName: "exportRecordingButton"
                    property string recordingArtifact: modelData.artifact
                    anchors.right: parent.right; anchors.rightMargin: 174; y: 8
                    width: 72; height: 30; label: "导出"
                    enabled: modelData.status === "Ready" && !videoSession.recording.catalogBusy
                        && !videoSession.recording.exporter.active
                    onClicked: { window.exportArtifact = recordingArtifact; window.recordingExportOpen = true }
                }
                Text {
                    x: 14; y: 43; width: parent.width - 150
                    text: new Date(modelData.savedMs).toLocaleString(Qt.locale(), "yyyy-MM-dd HH:mm:ss")
                        + "  ·  " + (modelData.bytes / 1048576).toFixed(2) + " MiB（登记大小）"
                    color: "#8ca3b4"; font.pixelSize: 12; elide: Text.ElideRight
                }
                Text {
                    anchors.right: parent.right; anchors.rightMargin: 14; y: 43
                    text: modelData.status === "Ready" ? "文件核对通过"
                        : modelData.status === "Missing" ? "文件已丢失" : "文件已变化"
                    color: modelData.status === "Ready" ? "#86cbb8" : "#eea48e"
                    font.pixelSize: 12
                }
            }
            Text {
                anchors.centerIn: parent
                visible: recordingsList.count === 0
                text: "暂无可显示的登记记录；查询异常或未完成文件请查看目录状态"
                color: "#8ca3b4"; font.pixelSize: 13
            }
        }
        Row {
            anchors.right: parent.right; anchors.rightMargin: 24
            anchors.bottom: parent.bottom; anchors.bottomMargin: 44
            spacing: 12
            VideoButton {
                objectName: "firstRecordingsButton"
                width: 78; height: 32; label: "最新页"
                enabled: !videoSession.recording.catalogBusy && videoSession.recording.catalogPage > 1
                onClicked: videoSession.recording.first_recordings()
            }
            VideoButton {
                objectName: "previousRecordingsButton"
                width: 78; height: 32; label: "上一页"
                enabled: !videoSession.recording.catalogBusy && videoSession.recording.catalogPage > 1
                onClicked: videoSession.recording.previous_recordings()
            }
            VideoButton {
                objectName: "nextRecordingsButton"
                width: 78; height: 32; label: "下一页"
                enabled: !videoSession.recording.catalogBusy && videoSession.recording.catalogHasNext
                onClicked: videoSession.recording.next_recordings()
            }
        }
        Text {
            x: 24; anchors.bottom: parent.bottom; anchors.bottomMargin: 16
            text: videoSession.recording.deleteStatus
            objectName: "recordingDeletionStatus"
            color: "#7d93a5"; font.pixelSize: 11
        }
    }
    Rectangle {
        objectName: "eventRecordingsPanel"
        anchors.fill: parent; z: 110
        visible: window.eventRecordingsOpen; color: "#0d151e"
        MouseArea { anchors.fill: parent }
        Text { x: 24; y: 20; text: "事件录像"; color: "#e3edf4"; font.pixelSize: 23 }
        Row {
            anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 20; spacing: 10
            VideoButton {
                objectName: "eventModeButton"
                width: 150; height: 32; label: "切至1080p60事件档"
                visible: !videoSession.eventRecording.mode_ready && !videoSession.eventRecording.enabled
                onClicked: videoSession.requestEventMode()
            }
            VideoButton {
                objectName: "toggleEventRecordingButton"
                width: 118; height: 32
                label: videoSession.eventRecording.enabled ? "关闭事件录像" : "开启事件录像"
                selected: videoSession.eventRecording.enabled
                onClicked: videoSession.toggleEventRecording()
            }
            VideoButton {
                objectName: "markEventButton"
                width: 84; height: 32; label: "标记事件"
                enabled: videoSession.eventRecording.enabled
                onClicked: videoSession.markEvent()
            }
            VideoButton {
                width: 72; height: 32; label: "刷新"
                onClicked: videoSession.refreshEventRecordings()
            }
            VideoButton {
                width: 72; height: 32; label: "返回"
                onClicked: window.eventRecordingsOpen = false
            }
        }
        Text {
            objectName: "eventRecordingStatus"
            x: 24; y: 68; width: parent.width - 48; height: 50; wrapMode: Text.Wrap
            color: videoSession.eventRecording.phase === "Error" ? "#eea48e" : "#86cbb8"
            font.pixelSize: 14; textFormat: Text.PlainText
            text: (videoSession.eventRecording.notice || "关闭状态，可检索已保存的事件")
                + " · " + window.eventPhaseLabel(videoSession.eventRecording.phase)
                + "\n预录" + videoSession.eventRecording.pre_seconds + "秒 / 延录" + videoSession.eventRecording.post_seconds + "秒 · 连续事件合并 · 静音"
                + " · 已保存 " + (videoSession.eventRecording.completed || 0)
                + (videoSession.eventRecording.error ? " · 请检查存储空间后重新开启" : "")
        }
        Row {
            x: 24; y: 126; spacing: 10
            Text { text: "预录(1–10秒)"; color: "#8ca3b4"; anchors.verticalCenter: parent.verticalCenter }
            Rectangle {
                width: 48; height: 30; color: "#23313f"; radius: 4
                TextInput { id: eventPre; anchors.fill: parent; anchors.margins: 6; text: "5"; color: "white"; validator: IntValidator { bottom: 1; top: 10 } }
            }
            Text { text: "延录(1–30秒)"; color: "#8ca3b4"; anchors.verticalCenter: parent.verticalCenter }
            Rectangle {
                width: 48; height: 30; color: "#23313f"; radius: 4
                TextInput { id: eventPost; anchors.fill: parent; anchors.margins: 6; text: "15"; color: "white"; validator: IntValidator { bottom: 1; top: 30 } }
            }
            VideoButton {
                width: 64; height: 30; label: "人形"; selected: videoSession.eventRecording.record_person
                enabled: !videoSession.eventRecording.enabled
                onClicked: videoSession.setEventRecordingPolicy(Number(eventPre.text), Number(eventPost.text), !selected, videoSession.eventRecording.record_motion)
            }
            VideoButton {
                width: 64; height: 30; label: "运动"; selected: videoSession.eventRecording.record_motion
                enabled: !videoSession.eventRecording.enabled
                onClicked: videoSession.setEventRecordingPolicy(Number(eventPre.text), Number(eventPost.text), videoSession.eventRecording.record_person, !selected)
            }
            VideoButton {
                width: 64; height: 30; label: "应用"; enabled: !videoSession.eventRecording.enabled && eventPre.acceptableInput && eventPost.acceptableInput
                onClicked: videoSession.setEventRecordingPolicy(Number(eventPre.text), Number(eventPost.text), videoSession.eventRecording.record_person, videoSession.eventRecording.record_motion)
            }
        }
        Row {
            x: 24; y: 168; spacing: 8
            Repeater {
                model: ["", "person", "motion", "manual"]
                VideoButton {
                    width: 64; height: 28; label: window.eventKindLabel(modelData)
                    selected: window.eventKind === modelData
                    enabled: !videoSession.eventRecording.search_busy
                    onClicked: { window.eventKind = modelData; videoSession.searchEventRecordings(modelData, window.eventRecentOnly ? 24 : 0) }
                }
            }
            VideoButton {
                width: 78; height: 28; label: "24小时"; selected: window.eventRecentOnly
                onClicked: { window.eventRecentOnly = !selected; videoSession.searchEventRecordings(window.eventKind, window.eventRecentOnly ? 24 : 0) }
            }
            VideoButton {
                width: 64; height: 28; label: "最新"
                onClicked: videoSession.searchEventRecordings(window.eventKind, window.eventRecentOnly ? 24 : 0)
            }
            VideoButton {
                width: 64; height: 28; label: "更早"
                enabled: !!videoSession.eventRecording.next_cursor && !videoSession.eventRecording.search_busy
                onClicked: videoSession.nextEventRecordings()
            }
        }
        ListView {
            x: 24; y: 210; width: parent.width - 48; height: parent.height - 234
            clip: true; spacing: 8
            model: videoSession.eventRecording.recent
            delegate: Rectangle {
                width: ListView.view.width; height: 80; radius: 7; color: "#16222d"
                Text {
                    x: 14; y: 12; width: parent.width - 140; elide: Text.ElideMiddle
                    text: modelData.artifact; color: "#dce7ed"; font.pixelSize: 14; textFormat: Text.PlainText
                }
                Text {
                    x: 14; y: 42; width: parent.width - 140; color: "#8ca3b4"; font.pixelSize: 13
                    text: (modelData.status === "Ready" ? "可回放" : "文件缺失或已变化")
                        + " · " + new Date(Number(modelData.saved_utc_ms || 0)).toLocaleString(Qt.locale(), "MM-dd hh:mm:ss")
                        + " · 预录 " + (Number(modelData.actual_pre_ms || 0) / 1000).toFixed(1)
                        + " 秒 · " + (modelData.events ? modelData.events.length : 0) + " 个事件"
                }
                VideoButton {
                    anchors.right: parent.right; anchors.rightMargin: 14; anchors.verticalCenter: parent.verticalCenter
                    width: 84; height: 32; label: "回放"
                    enabled: modelData.status === "Ready" && !videoSession.eventRecording.enabled
                    onClicked: {
                        window.recordingPlaybackOpen = true
                        videoSession.playEventRecording(modelData.artifact)
                    }
                }
            }
        }
    }
    function mediaStatusText() {
        var recording = videoSession.recording
        var publisher = videoSession.publisher
        var snapshot = videoSession.snapshot
        if (videoSession.audio.detail !== "网络声音关闭" && !videoSession.audio.active) {
            return "网络声音：" + videoSession.audio.detail
        }
        if (publisher.phase === "Error") {
            return "推流失败：" + publisher.detail
        }
        if (recording.phase === "Error") {
            switch (recording.failureReason) {
            case "storage_quota": return "录像存储配额已达上限，请检查已有文件或调整配额"
            case "storage_file_limit": return "单段录像达到文件限额，请降低码率或缩短时长"
            case "storage_reserve": return "可用空间不足，录像已停止保存"
            case "storage_busy": return "录像目录正由另一任务使用"
            case "storage_full": return "存储空间不足，录像未保存"
            case "storage_unavailable": return "录像目录不可写或不可访问"
            case "consumer_backpressure": return "录像处理拥塞，已停止保存"
            case "storage_io": return "录像写入失败，请检查存储设备"
            case "retention_reader_busy": return "最旧录像正在使用，循环清理已停止，已保存的分段仍保留"
            case "retention_writer_busy": return "录像目录正在使用，循环清理已停止"
            case "retention_inventory": return "录像目录存在缺失或变化文件，请检查后重试"
            case "retention_no_space": return "可回收录像不足，未删除未知文件，已停止录制"
            default: return "录像失败：" + recording.detail
            }
        }
        if (snapshot.phase === "Error") {
            return "抓拍失败：" + snapshot.detail
        }
        if (publisher.phase === "Recovering") {
            return "推流连接中断 · 等待重连，可点击停止推流"
        }
        if (publisher.phase === "Starting") {
            return "正在建立推流连接"
        }
        if (publisher.phase === "Stopping") {
            return "正在停止推流"
        }
        if (snapshot.active) {
            return "正在保存原始画面…"
        }
        if (recording.active) {
            if (recording.phase === "Finalizing") {
                return "正在保存录像…"
            }
            if (recording.sharedVideoEncoding) {
                return "60fps共享 H.265 · " + (recording.encodingBitrate / 1000000).toFixed(2)
                        + " Mbps · 推流与录像共用画质"
            }
            return "正在录像…"
        }
        if (recording.catalogNeedsAttention) {
            return recording.catalogStatus
        }
        if (publisher.active) {
            return "推流中 · " + publisher.videoBuffers + " 视频帧 · " + publisher.audioBuffers + " 音频包"
        }
        if (recording.phase === "Completed") {
            return recording.catalogStatus + " · 已保存：" + recording.artifact
        }
        if (snapshot.phase === "Completed") {
            return "抓拍已保存：" + snapshot.artifact
        }
        return videoSession.directDisplay ? "视频直显 · OpenGL ES 界面   /   共享采集与编码"
                                          : "Mali · OpenGL ES   /   共享采集 → 预览与录像"
    }
    Shortcut { sequence: "Escape"; onActivated: Qt.quit() }

    Rectangle {
        id: header
        width: parent.width
        height: 66
        color: "#121e29"
        Rectangle {
            x: 22
            y: 20
            width: 26
            height: 26
            radius: 7
            color: "#87dfca"
            Text { anchors.centerIn: parent; text: "V"; color: "#123833"; font.pixelSize: 18; font.weight: Font.Bold }
        }
        Column {
            x: 60
            anchors.verticalCenter: parent.verticalCenter
            spacing: 2
            Text { text: "RK VISION"; font.pixelSize: 17; font.letterSpacing: 2.2; color: "#eef5f5"; font.weight: Font.DemiBold }
            Text { text: "机器人视觉交互平台"; font.pixelSize: 10; color: "#748c9e" }
        }
        Row {
            x: 258
            anchors.verticalCenter: parent.verticalCenter
            spacing: 12
            Rectangle { width: 1; height: 23; color: "#33414d" }
            Text { text: "图像工作台"; color: "#c1d0dc"; font.pixelSize: 14; anchors.verticalCenter: parent.verticalCenter }
            Rectangle {
                width: 84
                height: 22
                radius: 11
                color: "#203b37"
                Text { anchors.centerIn: parent; text: videoSession.directDisplay ? "DRM PLANE" : "GPU SHADER"; color: "#92ddc3"; font.pixelSize: 9; font.letterSpacing: 0.6 }
            }
        }
        Row {
            anchors.right: parent.right
            anchors.rightMargin: 20
            anchors.verticalCenter: parent.verticalCenter
            spacing: 10
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: "RK3576"
                font.family: "monospace"
                font.pixelSize: 12
                color: "#718a9d"
            }
            VideoButton {
                width: 62; height: 30; label: "输入配置"
                onClicked: { publishPanel.visible = false; inputPanel.refresh(); inputPanel.visible = !inputPanel.visible }
            }
            VideoButton {
                width: 62; height: 30; label: "推流"; selected: videoSession.publisher.active
                onClicked: { inputPanel.visible = false; publishPanel.visible = !publishPanel.visible }
            }
            VideoButton { width: 62; height: 30; label: "退出"; onClicked: Qt.quit() }
        }
        Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: "#283744" }
    }

    Item {
        id: workspace
        anchors.top: header.bottom
        anchors.bottom: footer.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: 18
        VideoInspector {
            id: inspector
            enabled: !videoSession.directDisplay
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.right: parent.right
            width: window.width < 1100 ? 224 : 254
        }
        Column {
            id: previewColumn
            anchors.left: parent.left
            anchors.right: inspector.left
            anchors.rightMargin: 16
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            spacing: 12
            Row {
                width: parent.width
                height: 29
                spacing: 8
                Text { text: "实时预览"; color: "#e5ecf1"; font.pixelSize: 17; font.weight: Font.DemiBold }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: videoSession.source === "camera" ? " /  IMX415" : videoSession.source === "network" ? " /  网络视频" : " /  校准测试源"
                    font.pixelSize: 12
                    color: "#7590a1"
                }
                VideoButton {
                    objectName: "npuDetectionButton"
                    width: 94
                    height: 28
                    label: videoSession.independentVision
                           ? (videoSession.detecting ? "隐藏人形框" : "显示人形框")
                           : (videoSession.detecting ? "停止检测" : "人形检测")
                    selected: videoSession.detecting
                    enabled: window.running && !videoSession.input.busy
                    onClicked: videoSession.interaction.request(videoSession.detecting ? "DetectionStop" : "DetectionStart")
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: videoSession.detectionDetail
                    width: Math.min(210, parent.width * 0.3)
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                    color: videoSession.detecting ? "#92ddc3" : "#8297a8"
                    font.pixelSize: 11
                }
                VideoButton {
                    width: 102; height: 28
                    label: viewport.roiSelecting ? "取消框选" : "框选监控区"
                    selected: viewport.roiSelecting
                    enabled: window.running && !videoSession.input.busy
                    onClicked: viewport.roiSelecting = !viewport.roiSelecting
                }
                VideoButton {
                    visible: videoSession.source === "network"
                    width: 110; height: 28
                    label: videoSession.audio.active ? "关闭网络声音" : "开启网络声音"
                    selected: videoSession.audio.active
                    enabled: window.running && !videoSession.input.busy
                    onClicked: videoSession.toggleNetworkAudio()
                }
            }
            Rectangle {
                id: previewCard
                width: parent.width
                height: parent.height - 29 - toolbar.height - metrics.height - 36
                color: videoSession.directDisplay ? "transparent" : "#070e15"
                radius: 10
                border.color: "#30404b"
                VideoViewport {
                    id: viewport
                    objectName: "renderViewport"
                    anchors.fill: parent
                    anchors.margins: 1
                    mode: inspector.mode
                    brightness: inspector.brightness
                    contrast: inspector.contrast
                    saturation: inspector.saturation
                    sharpness: inspector.sharpness
                    gridEnabled: inspector.gridEnabled
                }
                Rectangle {
                    objectName: "networkUnavailableMask"
                    anchors.fill: parent
                    radius: 10
                    color: "#070e15"
                    visible: videoSession.source === "network" && (!window.running || videoSession.receivedFrames === 0)
                    Text {
                        anchors.centerIn: parent
                        width: parent.width - 40
                        wrapMode: Text.WordWrap
                        horizontalAlignment: Text.AlignHCenter
                        color: "#a8c3ce"
                        text: videoSession.detail
                    }
                }
            }
            Rectangle {
                id: toolbar
                width: parent.width
                height: 51
                radius: 9
                color: "#16222d"
                border.color: "#283845"
                Row {
                    anchors.left: parent.left
                    anchors.leftMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 8
                    VideoButton {
                        width: window.width < 1100 ? 98 : 118
                        height: 32
                        primary: true
                        label: videoSession.phase === "Starting" ? "取消启动" : window.running ? "停止预览" : "启动预览"
                        enabled: !videoSession.input.busy
                        onClicked: videoSession.interaction.request(window.active ? "PreviewStop" : "PreviewStart")
                    }
                    Rectangle { width: 1; height: 24; color: "#324350"; anchors.verticalCenter: parent.verticalCenter }
                    VideoButton {
                        objectName: "renderModeButton"
                        width: 84
                        height: 32
                        visible: videoSession.renderingSelectable && videoSession.source === "camera"
                        label: videoSession.directDisplay ? "图像调整" : "原始直显"
                        enabled: !videoSession.input.busy && videoSession.phase !== "Starting"
                            && !videoSession.recording.active && !videoSession.publisher.active
                            && !videoSession.snapshot.active && !videoSession.detecting
                        onClicked: {
                            if (videoSession.selectRendering(videoSession.directDisplay))
                                inspector.applyPreset(0)
                        }
                    }
                    VideoButton { width: 72; height: 32; label: "旋转 90°"; enabled: !videoSession.directDisplay; onClicked: videoSession.rotate() }
                    VideoButton { width: 58; height: 32; label: "镜像"; enabled: !videoSession.directDisplay; selected: videoSession.mirrored; onClicked: videoSession.toggleMirror() }
                    VideoButton { visible: window.width >= 1100; width: 58; height: 32; label: "重置"; enabled: !videoSession.directDisplay; onClicked: inspector.applyPreset(0) }
                    VideoButton {
                        width: 100
                        height: 32
                        selected: videoSession.recording.active
                        enabled: (!videoSession.publisher.active || videoSession.concurrentEncodingAllowed) && !videoSession.input.busy && !videoSession.recording.catalogBusy && videoSession.recording.phase !== "Starting" && videoSession.recording.phase !== "Finalizing"
                        label: videoSession.recording.phase === "Starting" ? "准备录像…"
                             : videoSession.recording.phase === "Finalizing" ? "保存中…"
                             : videoSession.recording.active ? "结束录像"
                             : videoSession.source === "network" ? "录制网络流" : videoSession.recording.microphone ? "录像 · MIC" : "录像 · 静音"
                        onClicked: videoSession.interaction.request(videoSession.recording.active ? "RecordingStop" : "RecordingStart")
                    }
                    VideoButton {
                        width: 66
                        height: 32
                        label: videoSession.snapshot.active ? "抓拍中…" : "抓拍"
                        enabled: window.running && !videoSession.input.busy && !videoSession.snapshot.active
                        onClicked: videoSession.interaction.request("Snapshot")
                    }
                }
                VideoButton {
                    objectName: "openRecordingsButton"
                    anchors.right: parent.right
                    anchors.rightMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    width: 76; height: 32; label: "录像目录"
                    onClicked: window.recordingsOpen = true
                }
            }
            Row {
                id: metrics
                width: parent.width
                height: 66
                spacing: 8
                Repeater {
                    // Stable delegates: changing a counter must not rebuild all cards.
                    model: 4
                    Rectangle {
                        width: (metrics.width - 24) / 4
                        height: 66
                        radius: 9
                        color: "#15212c"
                        border.color: "#283744"
                        Text { x: 12; y: 10; text: ["输入帧率", "已提交视频帧", "Sink 丢帧", "录像 · 最长20秒"][index]; color: "#7d93a5"; font.pixelSize: 10 }
                        Row {
                            x: 12
                            y: 29
                            spacing: 6
                            Text { text: index === 0 ? videoSession.videoFps.toFixed(1)
                                : index === 1 ? videoSession.renderedFrames.toString()
                                : index === 2 ? videoSession.droppedFrames.toString()
                                : videoSession.recording.active && videoSession.recording.sharedVideoEncoding ? "60fps共享 H.265 · " + (videoSession.recording.encodingBitrate / 1000000).toFixed(2) + " Mbps · 推流与录像共用画质"
                : videoSession.recording.phase === "Completed" ? "已保存"
                                : videoSession.recording.phase === "Recording" ? "录制中"
                                : videoSession.recording.phase === "Finalizing" ? "保存中"
                                : videoSession.recording.phase === "Starting" ? "准备中"
                                : videoSession.recording.phase === "Error" ? "失败" : "待机"; color: "#dce7ed"; font.family: "monospace"; font.pixelSize: 21 }
                            Text { text: index === 0 ? "fps" : index === 3 ? "" : "frames"; color: "#657e91"; font.pixelSize: 9; anchors.bottom: parent.bottom; anchors.bottomMargin: 3 }
                        }
                    }
                }
            }
        }
    }
    VideoPublishPanel {
        id: publishPanel
        visible: false
        anchors.horizontalCenter: parent.horizontalCenter
        y: header.height + 18
        z: 10
    }
    VideoInputPanel {
        id: inputPanel
        visible: false
        anchors.horizontalCenter: parent.horizontalCenter
        y: header.height + 18
        z: 10
    }
    Rectangle {
        id: footer
        anchors.bottom: parent.bottom
        width: parent.width
        height: 29
        color: "#111c26"
        property string wiredIp: ""
        Timer {
            interval: 2000
            running: true
            repeat: true
            triggeredOnStart: true
            onTriggered: footer.wiredIp = videoSession.wiredAddress()
        }
        Text {
            id: wiredAddress
            objectName: "wiredAddress"
            anchors.right: parent.right
            anchors.rightMargin: 20
            anchors.verticalCenter: parent.verticalCenter
            text: footer.wiredIp.length > 0 ? "SSH  " + footer.wiredIp : "有线网口未获得 IPv4"
            color: "#b7d6d5"
            font.pixelSize: 12
        }
        Text {
            x: 20
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width - 370
            elide: Text.ElideRight
            objectName: "mediaStatus"
            text: window.mediaStatusText()
            color: "#6a8498"
            font.pixelSize: 10
        }
        Text {
            anchors.right: wiredAddress.left
            anchors.rightMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            text: videoSession.interaction.detail
            width: parent.width >= 1024 ? 178 : 144
            elide: Text.ElideLeft
            textFormat: Text.PlainText
            color: "#4f6b7e"
            font.pixelSize: 9
            font.letterSpacing: 1
        }
    }
}

