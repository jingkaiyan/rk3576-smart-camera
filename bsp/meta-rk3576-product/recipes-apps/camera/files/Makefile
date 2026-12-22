INCLUDES :=  -I. -Ithird_party/libfvad/include -Ithird_party/libfvad/src -Isupport/sdk/rknn-2.3.0/include -isystem sdk/. -isystem sdk/qt5 -isystem sdk/qt5/QtCore -isystem sdk/qt5/QtGui -isystem sdk/qt5/QtNetwork -isystem sdk/qt5/QtQml -isystem sdk/qt5/QtQuick -isystem sdk/qt5/QtQmlModels -isystem sdk/glib-2.0 -isystem sdk/gstreamer-1.0 -isystem sdk/libdrm -isystem sdk/rga -isystem sdk/json-c
all: k7-probe k7_pair dma_session video_ui stream_service monitor_service display_setup camera_substreams srt_control srt_link srt_direct srt_udp_proxy k7_signal resource_status dma_capture_service rkcam-memstat rkcam-trace

k7_pair__k7_pair.cpp.o: k7_pair.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

k7_pair__k7_mdns.cpp.o: k7_mdns.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

k7_pair: k7_pair__k7_pair.cpp.o k7_pair__k7_mdns.cpp.o
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ -lssl -lcrypto -lpthread -l:libgio-2.0.so -l:libgobject-2.0.so -l:libglib-2.0.so -ldl -pthread -Wl,--end-group

dma_session__dma_session_main.cpp.o: dma_session_main.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

dma_session: dma_session__dma_session_main.cpp.o
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ -lpthread -ldl -pthread -Wl,--end-group

video_ui__qt_video_main.cpp.o: qt_video_main.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

video_ui__qrc_qt_video.cpp.o: qrc_qt_video.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_atomic_display.cpp.o: qt_atomic_display.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_atomic_mirror.cpp.o: qt_atomic_mirror.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_remote_input.cpp.o: qt_remote_input.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_drm_remote.cpp.o: qt_drm_remote.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__drm_writeback.cpp.o: drm_writeback.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_display_geometry.cpp.o: qt_display_geometry.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_drm_preview.cpp.o: qt_drm_preview.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_preferences.cpp.o: qt_preferences.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__moc_qt_preferences.cpp.o: moc_qt_preferences.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_event_log.cpp.o: qt_event_log.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__moc_qt_event_log.cpp.o: moc_qt_event_log.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_roi_capture.cpp.o: qt_roi_capture.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__moc_qt_roi_capture.cpp.o: moc_qt_roi_capture.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_interaction_controller.cpp.o: qt_interaction_controller.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__moc_qt_interaction_controller.cpp.o: moc_qt_interaction_controller.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_audio_playback.cpp.o: qt_audio_playback.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__moc_qt_audio_playback.cpp.o: moc_qt_audio_playback.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_publish_controller.cpp.o: qt_publish_controller.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__moc_qt_publish_controller.cpp.o: moc_qt_publish_controller.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_video_session.cpp.o: qt_video_session.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_task_service.cpp.o: qt_task_service.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_input_controller.cpp.o: qt_input_controller.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__moc_qt_input_controller.cpp.o: moc_qt_input_controller.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__snapshot_encoder.cpp.o: snapshot_encoder.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_snapshot_controller.cpp.o: qt_snapshot_controller.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__moc_qt_snapshot_controller.cpp.o: moc_qt_snapshot_controller.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_recording_controller.cpp.o: qt_recording_controller.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__moc_qt_recording_controller.cpp.o: moc_qt_recording_controller.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_recording_export.cpp.o: qt_recording_export.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__moc_qt_recording_export.cpp.o: moc_qt_recording_export.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__qt_recording_playback.cpp.o: qt_recording_playback.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__moc_qt_recording_playback.cpp.o: moc_qt_recording_playback.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

rkrobot_qt_preview__moc_qt_video_session.cpp.o: moc_qt_video_session.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_DDS_CONTROL=0 -DRKROBOT_UI_K7=1 $(INCLUDES) -c $< -o $@

librkrobot_qt_preview.a: rkrobot_qt_preview__qt_atomic_display.cpp.o rkrobot_qt_preview__qt_atomic_mirror.cpp.o rkrobot_qt_preview__qt_remote_input.cpp.o rkrobot_qt_preview__qt_drm_remote.cpp.o rkrobot_qt_preview__drm_writeback.cpp.o rkrobot_qt_preview__qt_display_geometry.cpp.o rkrobot_qt_preview__qt_drm_preview.cpp.o rkrobot_qt_preview__qt_preferences.cpp.o rkrobot_qt_preview__moc_qt_preferences.cpp.o rkrobot_qt_preview__qt_event_log.cpp.o rkrobot_qt_preview__moc_qt_event_log.cpp.o rkrobot_qt_preview__qt_roi_capture.cpp.o rkrobot_qt_preview__moc_qt_roi_capture.cpp.o rkrobot_qt_preview__qt_interaction_controller.cpp.o rkrobot_qt_preview__moc_qt_interaction_controller.cpp.o rkrobot_qt_preview__qt_audio_playback.cpp.o rkrobot_qt_preview__moc_qt_audio_playback.cpp.o rkrobot_qt_preview__qt_publish_controller.cpp.o rkrobot_qt_preview__moc_qt_publish_controller.cpp.o rkrobot_qt_preview__qt_video_session.cpp.o rkrobot_qt_preview__qt_task_service.cpp.o rkrobot_qt_preview__qt_input_controller.cpp.o rkrobot_qt_preview__moc_qt_input_controller.cpp.o rkrobot_qt_preview__snapshot_encoder.cpp.o rkrobot_qt_preview__qt_snapshot_controller.cpp.o rkrobot_qt_preview__moc_qt_snapshot_controller.cpp.o rkrobot_qt_preview__qt_recording_controller.cpp.o rkrobot_qt_preview__moc_qt_recording_controller.cpp.o rkrobot_qt_preview__qt_recording_export.cpp.o rkrobot_qt_preview__moc_qt_recording_export.cpp.o rkrobot_qt_preview__qt_recording_playback.cpp.o rkrobot_qt_preview__moc_qt_recording_playback.cpp.o rkrobot_qt_preview__moc_qt_video_session.cpp.o
	$(AR) rcs $@ $^

rkrobot_app_release__app_release_lease.cpp.o: app_release_lease.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_app_release.a: rkrobot_app_release__app_release_lease.cpp.o
	$(AR) rcs $@ $^

rkrobot_queue_observer__gst_queue_observer.cpp.o: gst_queue_observer.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_queue_observer.a: rkrobot_queue_observer__gst_queue_observer.cpp.o
	$(AR) rcs $@ $^

rkrobot_event_journal__event_journal.cpp.o: event_journal.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_event_journal.a: rkrobot_event_journal__event_journal.cpp.o
	$(AR) rcs $@ $^

rkrobot_roi__roi_monitor.cpp.o: roi_monitor.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_roi__roi_capture_policy.cpp.o: roi_capture_policy.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_roi.a: rkrobot_roi__roi_monitor.cpp.o rkrobot_roi__roi_capture_policy.cpp.o
	$(AR) rcs $@ $^

rkrobot_gst_stream__media_stream.cpp.o: media_stream.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_ENABLE_K7_CAPTURE=1 $(INCLUDES) -c $< -o $@

rkrobot_gst_stream__media_diagnostics.cpp.o: media_diagnostics.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_ENABLE_K7_CAPTURE=1 $(INCLUDES) -c $< -o $@

librkrobot_gst_stream.a: rkrobot_gst_stream__media_stream.cpp.o rkrobot_gst_stream__media_diagnostics.cpp.o
	$(AR) rcs $@ $^

rkrobot_gst_recorder__media_recorder.cpp.o: media_recorder.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_ENABLE_K7_CAPTURE=1 $(INCLUDES) -c $< -o $@

rkrobot_gst_recorder__recording_segments.cpp.o: recording_segments.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_ENABLE_K7_CAPTURE=1 $(INCLUDES) -c $< -o $@

librkrobot_gst_recorder.a: rkrobot_gst_recorder__media_recorder.cpp.o rkrobot_gst_recorder__recording_segments.cpp.o
	$(AR) rcs $@ $^

rkrobot_media_capture__media_capture.cpp.o: media_capture.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_media_capture.a: rkrobot_media_capture__media_capture.cpp.o
	$(AR) rcs $@ $^

rkrobot_shared_video_encoder__shared_video_encoder.cpp.o: shared_video_encoder.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_shared_video_encoder.a: rkrobot_shared_video_encoder__shared_video_encoder.cpp.o
	$(AR) rcs $@ $^

rkrobot_gst_keyframe__gst_keyframe.cpp.o: gst_keyframe.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_gst_keyframe.a: rkrobot_gst_keyframe__gst_keyframe.cpp.o
	$(AR) rcs $@ $^

rkrobot_detection_worker__detection_worker.cpp.o: detection_worker.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_detection_worker.a: rkrobot_detection_worker__detection_worker.cpp.o
	$(AR) rcs $@ $^

rkrobot_scene_motion__scene_motion.cpp.o: scene_motion.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_scene_motion.a: rkrobot_scene_motion__scene_motion.cpp.o
	$(AR) rcs $@ $^

rkrobot_object_detector__object_detector.cpp.o: object_detector.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_object_detector.a: rkrobot_object_detector__object_detector.cpp.o
	$(AR) rcs $@ $^

rkrobot_detection_postprocess__detection_postprocess.cpp.o: detection_postprocess.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_detection_postprocess.a: rkrobot_detection_postprocess__detection_postprocess.cpp.o
	$(AR) rcs $@ $^

rkrobot_rga_preprocessor__rga_preprocessor.cpp.o: rga_preprocessor.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_HAS_RGA=1 $(INCLUDES) -c $< -o $@

rkrobot_rga_preprocessor__dma_color.cpp.o: dma_color.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_HAS_RGA=1 $(INCLUDES) -c $< -o $@

rkrobot_rga_preprocessor__gst_preview_resize.cpp.o: gst_preview_resize.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_HAS_RGA=1 $(INCLUDES) -c $< -o $@

rkrobot_rga_preprocessor__gst_dma_pool.cpp.o: gst_dma_pool.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_HAS_RGA=1 $(INCLUDES) -c $< -o $@

librkrobot_rga_preprocessor.a: rkrobot_rga_preprocessor__rga_preprocessor.cpp.o rkrobot_rga_preprocessor__dma_color.cpp.o rkrobot_rga_preprocessor__gst_preview_resize.cpp.o rkrobot_rga_preprocessor__gst_dma_pool.cpp.o
	$(AR) rcs $@ $^

rkrobot_jpeg_preview__jpeg_preview.cpp.o: jpeg_preview.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_jpeg_preview.a: rkrobot_jpeg_preview__jpeg_preview.cpp.o
	$(AR) rcs $@ $^

rkrobot_shared_video__shared_video_source.cpp.o: shared_video_source.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_shared_video__gst_dma_camera.cpp.o: gst_dma_camera.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_shared_video__gst_dma_ipc.cpp.o: gst_dma_ipc.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_shared_video__dma_capture_service.cpp.o: dma_capture_service.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_shared_video.a: rkrobot_shared_video__shared_video_source.cpp.o rkrobot_shared_video__gst_dma_camera.cpp.o rkrobot_shared_video__gst_dma_ipc.cpp.o rkrobot_shared_video__dma_capture_service.cpp.o
	$(AR) rcs $@ $^

rkrobot_pull_graph__media_pull_graph.cpp.o: media_pull_graph.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_pull_graph.a: rkrobot_pull_graph__media_pull_graph.cpp.o
	$(AR) rcs $@ $^

rkrobot_audio_output__audio_output.cpp.o: audio_output.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_audio_output.a: rkrobot_audio_output__audio_output.cpp.o
	$(AR) rcs $@ $^

rkrobot_dma_ipc__dma_frame_ipc.cpp.o: dma_frame_ipc.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_dma_ipc.a: rkrobot_dma_ipc__dma_frame_ipc.cpp.o
	$(AR) rcs $@ $^

rkvision_camera__video_io.cpp.o: video_io.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkvision_camera__camera_capture.cpp.o: camera_capture.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkvision_camera.a: rkvision_camera__video_io.cpp.o rkvision_camera__camera_capture.cpp.o
	$(AR) rcs $@ $^

rkrobot_gst_mpp_backend__gst_mpp_backend.cpp.o: gst_mpp_backend.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread  -DRKROBOT_PROJECT_MPP_COLOR=1 $(INCLUDES) -c $< -o $@

librkrobot_gst_mpp_backend.a: rkrobot_gst_mpp_backend__gst_mpp_backend.cpp.o
	$(AR) rcs $@ $^

rkrobot_media_timeline__media_timeline.cpp.o: media_timeline.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_media_timeline.a: rkrobot_media_timeline__media_timeline.cpp.o
	$(AR) rcs $@ $^

rkrobot_gst_timestamp_guard__gst_timestamp_guard.cpp.o: gst_timestamp_guard.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_gst_timestamp_guard.a: rkrobot_gst_timestamp_guard__gst_timestamp_guard.cpp.o
	$(AR) rcs $@ $^

rkrobot_input_timestamp_guard__input_timestamp_guard.cpp.o: input_timestamp_guard.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_input_timestamp_guard.a: rkrobot_input_timestamp_guard__input_timestamp_guard.cpp.o
	$(AR) rcs $@ $^

rkrobot_jpeg_format__jpeg_format.cpp.o: jpeg_format.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_jpeg_format.a: rkrobot_jpeg_format__jpeg_format.cpp.o
	$(AR) rcs $@ $^

rkrobot_publish_recovery__publish_recovery.cpp.o: publish_recovery.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_publish_recovery.a: rkrobot_publish_recovery__publish_recovery.cpp.o
	$(AR) rcs $@ $^

rkrobot_stream_config__media_stream_config.cpp.o: media_stream_config.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_stream_config.a: rkrobot_stream_config__media_stream_config.cpp.o
	$(AR) rcs $@ $^

rkrobot_media_pipeline__media_pipeline.cpp.o: media_pipeline.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_media_pipeline.a: rkrobot_media_pipeline__media_pipeline.cpp.o
	$(AR) rcs $@ $^

rkrobot_network_recovery__network_recovery.cpp.o: network_recovery.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_network_recovery.a: rkrobot_network_recovery__network_recovery.cpp.o
	$(AR) rcs $@ $^

rkrobot_event_recording__event_recording.cpp.o: event_recording.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_event_recording__event_clip_store.cpp.o: event_clip_store.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_event_recording.a: rkrobot_event_recording__event_recording.cpp.o rkrobot_event_recording__event_clip_store.cpp.o
	$(AR) rcs $@ $^

rkrobot_recording_export__recording_export.cpp.o: recording_export.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_recording_export.a: rkrobot_recording_export__recording_export.cpp.o
	$(AR) rcs $@ $^

rkrobot_recording_catalog__recording_catalog.cpp.o: recording_catalog.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_recording_catalog__recording_catalog_store.cpp.o: recording_catalog_store.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_recording_catalog__recording_retention.cpp.o: recording_retention.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_recording_catalog__recording_read.cpp.o: recording_read.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_recording_catalog__recording_delete.cpp.o: recording_delete.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_recording_catalog.a: rkrobot_recording_catalog__recording_catalog.cpp.o rkrobot_recording_catalog__recording_catalog_store.cpp.o rkrobot_recording_catalog__recording_retention.cpp.o rkrobot_recording_catalog__recording_read.cpp.o rkrobot_recording_catalog__recording_delete.cpp.o
	$(AR) rcs $@ $^

rkrobot_recording_storage__recording_storage.cpp.o: recording_storage.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_recording_storage.a: rkrobot_recording_storage__recording_storage.cpp.o
	$(AR) rcs $@ $^

rkrobot_ipc__media_protocol.cpp.o: media_protocol.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_ipc.a: rkrobot_ipc__media_protocol.cpp.o
	$(AR) rcs $@ $^

rkrobot_shared_audio__shared_audio_source.cpp.o: shared_audio_source.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_shared_audio.a: rkrobot_shared_audio__shared_audio_source.cpp.o
	$(AR) rcs $@ $^

rkrobot_media_input_gate__media_input_gate.cpp.o: media_input_gate.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_media_input_gate.a: rkrobot_media_input_gate__media_input_gate.cpp.o
	$(AR) rcs $@ $^

rkrobot_gst_speech_filter__gst_speech_filter.cpp.o: gst_speech_filter.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_gst_speech_filter__gst_speech_branch.cpp.o: gst_speech_branch.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_gst_speech_filter.a: rkrobot_gst_speech_filter__gst_speech_filter.cpp.o rkrobot_gst_speech_filter__gst_speech_branch.cpp.o
	$(AR) rcs $@ $^

rkrobot_speech_denoiser__speech_denoiser.cpp.o: speech_denoiser.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_speech_denoiser__realtime_speech_filter.cpp.o: realtime_speech_filter.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_speech_denoiser.a: rkrobot_speech_denoiser__speech_denoiser.cpp.o rkrobot_speech_denoiser__realtime_speech_filter.cpp.o
	$(AR) rcs $@ $^

rkrobot_speech_capture__speech_capture.cpp.o: speech_capture.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_speech_capture.a: rkrobot_speech_capture__speech_capture.cpp.o
	$(AR) rcs $@ $^

rkrobot_speech_vad__speech_vad.cpp.o: speech_vad.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_speech_vad.a: rkrobot_speech_vad__speech_vad.cpp.o
	$(AR) rcs $@ $^

rkrobot_fvad__third_party_libfvad_src_fvad.c.o: third_party/libfvad/src/fvad.c
	$(CC) $(CFLAGS) -std=gnu11 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_fvad__third_party_libfvad_src_signal_processing_division_operations.c.o: third_party/libfvad/src/signal_processing/division_operations.c
	$(CC) $(CFLAGS) -std=gnu11 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_fvad__third_party_libfvad_src_signal_processing_energy.c.o: third_party/libfvad/src/signal_processing/energy.c
	$(CC) $(CFLAGS) -std=gnu11 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_fvad__third_party_libfvad_src_signal_processing_get_scaling_square.c.o: third_party/libfvad/src/signal_processing/get_scaling_square.c
	$(CC) $(CFLAGS) -std=gnu11 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_fvad__third_party_libfvad_src_signal_processing_resample_48khz.c.o: third_party/libfvad/src/signal_processing/resample_48khz.c
	$(CC) $(CFLAGS) -std=gnu11 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_fvad__third_party_libfvad_src_signal_processing_resample_by_2_internal.c.o: third_party/libfvad/src/signal_processing/resample_by_2_internal.c
	$(CC) $(CFLAGS) -std=gnu11 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_fvad__third_party_libfvad_src_signal_processing_resample_fractional.c.o: third_party/libfvad/src/signal_processing/resample_fractional.c
	$(CC) $(CFLAGS) -std=gnu11 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_fvad__third_party_libfvad_src_signal_processing_spl_inl.c.o: third_party/libfvad/src/signal_processing/spl_inl.c
	$(CC) $(CFLAGS) -std=gnu11 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_fvad__third_party_libfvad_src_vad_vad_core.c.o: third_party/libfvad/src/vad/vad_core.c
	$(CC) $(CFLAGS) -std=gnu11 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_fvad__third_party_libfvad_src_vad_vad_filterbank.c.o: third_party/libfvad/src/vad/vad_filterbank.c
	$(CC) $(CFLAGS) -std=gnu11 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_fvad__third_party_libfvad_src_vad_vad_gmm.c.o: third_party/libfvad/src/vad/vad_gmm.c
	$(CC) $(CFLAGS) -std=gnu11 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_fvad__third_party_libfvad_src_vad_vad_sp.c.o: third_party/libfvad/src/vad/vad_sp.c
	$(CC) $(CFLAGS) -std=gnu11 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_fvad.a: rkrobot_fvad__third_party_libfvad_src_fvad.c.o rkrobot_fvad__third_party_libfvad_src_signal_processing_division_operations.c.o rkrobot_fvad__third_party_libfvad_src_signal_processing_energy.c.o rkrobot_fvad__third_party_libfvad_src_signal_processing_get_scaling_square.c.o rkrobot_fvad__third_party_libfvad_src_signal_processing_resample_48khz.c.o rkrobot_fvad__third_party_libfvad_src_signal_processing_resample_by_2_internal.c.o rkrobot_fvad__third_party_libfvad_src_signal_processing_resample_fractional.c.o rkrobot_fvad__third_party_libfvad_src_signal_processing_spl_inl.c.o rkrobot_fvad__third_party_libfvad_src_vad_vad_core.c.o rkrobot_fvad__third_party_libfvad_src_vad_vad_filterbank.c.o rkrobot_fvad__third_party_libfvad_src_vad_vad_gmm.c.o rkrobot_fvad__third_party_libfvad_src_vad_vad_sp.c.o
	$(AR) rcs $@ $^

rkrobot_task_store__task_store.cpp.o: task_store.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_task_store.a: rkrobot_task_store__task_store.cpp.o
	$(AR) rcs $@ $^

rkrobot_control__media_control.cpp.o: media_control.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_control.a: rkrobot_control__media_control.cpp.o
	$(AR) rcs $@ $^

rkrobot_local_socket__local_socket_guard.cpp.o: local_socket_guard.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_local_socket.a: rkrobot_local_socket__local_socket_guard.cpp.o
	$(AR) rcs $@ $^

rkrobot_resource_governor__resource_governor.cpp.o: resource_governor.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_resource_governor__linux_resource_sampler.cpp.o: linux_resource_sampler.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_resource_governor.a: rkrobot_resource_governor__resource_governor.cpp.o rkrobot_resource_governor__linux_resource_sampler.cpp.o
	$(AR) rcs $@ $^

rkrobot_linux_resources__linux_resource_metrics.cpp.o: linux_resource_metrics.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_linux_resources.a: rkrobot_linux_resources__linux_resource_metrics.cpp.o
	$(AR) rcs $@ $^

rkrobot_frequency__frequency_lease.cpp.o: frequency_lease.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_frequency__frequency_lease_client.cpp.o: frequency_lease_client.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_frequency.a: rkrobot_frequency__frequency_lease.cpp.o rkrobot_frequency__frequency_lease_client.cpp.o
	$(AR) rcs $@ $^

video_ui: video_ui__qt_video_main.cpp.o video_ui__qrc_qt_video.cpp.o librkrobot_qt_preview.a librkrobot_app_release.a librkrobot_queue_observer.a librkrobot_event_journal.a librkrobot_roi.a librkrobot_gst_stream.a librkrobot_gst_recorder.a librkrobot_media_capture.a librkrobot_shared_video_encoder.a librkrobot_gst_keyframe.a librkrobot_detection_worker.a librkrobot_scene_motion.a librkrobot_object_detector.a librkrobot_detection_postprocess.a librkrobot_rga_preprocessor.a librkrobot_jpeg_preview.a librkrobot_shared_video.a librkrobot_pull_graph.a librkrobot_audio_output.a librkrobot_dma_ipc.a librkvision_camera.a librkrobot_gst_mpp_backend.a librkrobot_media_timeline.a librkrobot_gst_timestamp_guard.a librkrobot_input_timestamp_guard.a librkrobot_jpeg_format.a librkrobot_publish_recovery.a librkrobot_stream_config.a librkrobot_media_pipeline.a librkrobot_network_recovery.a librkrobot_event_recording.a librkrobot_recording_export.a librkrobot_recording_catalog.a librkrobot_recording_storage.a librkrobot_ipc.a librkrobot_shared_audio.a librkrobot_media_input_gate.a librkrobot_gst_speech_filter.a librkrobot_speech_denoiser.a librkrobot_speech_capture.a librkrobot_speech_vad.a librkrobot_fvad.a librkrobot_task_store.a librkrobot_control.a librkrobot_local_socket.a librkrobot_resource_governor.a librkrobot_linux_resources.a librkrobot_frequency.a
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ -l:libEGL.so -l:libmali.so -l:libmali-hook.so -l:libdrm.so -l:libQt5Gui.so -l:libQt5Qml.so -l:libQt5Quick.so -l:libQt5Network.so -l:libQt5QmlModels.so -l:librga.so -l:libgstallocators-1.0.so -l:libgstvideo-1.0.so -l:libQt5Core.so -l:libgstapp-1.0.so -l:libgstbase-1.0.so -l:libjson-c.so -l:libgstreamer-1.0.so -l:libgobject-2.0.so -l:libglib-2.0.so -ldl -l:libsqlite3.so -lpthread -ldl -pthread -Wl,--end-group

stream_service__stream_service_main.cpp.o: stream_service_main.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkrobot_encoded_pool__encoded_pool.cpp.o: encoded_pool.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_encoded_pool.a: rkrobot_encoded_pool__encoded_pool.cpp.o
	$(AR) rcs $@ $^

rkrobot_network_rate__network_rate.cpp.o: network_rate.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

librkrobot_network_rate.a: rkrobot_network_rate__network_rate.cpp.o
	$(AR) rcs $@ $^

stream_service: stream_service__stream_service_main.cpp.o librkrobot_encoded_pool.a librkrobot_gst_stream.a librkrobot_shared_video_encoder.a librkrobot_shared_audio.a librkrobot_network_rate.a librkrobot_media_capture.a librkrobot_shared_video_encoder.a librkrobot_shared_audio.a librkrobot_shared_video.a librkrobot_dma_ipc.a librkrobot_local_socket.a librkvision_camera.a librkrobot_media_timeline.a librkrobot_gst_timestamp_guard.a librkrobot_input_timestamp_guard.a librkrobot_gst_speech_filter.a librkrobot_speech_denoiser.a librkrobot_speech_capture.a librkrobot_speech_vad.a librkrobot_fvad.a librkrobot_gst_mpp_backend.a librkrobot_pull_graph.a librkrobot_stream_config.a librkrobot_media_pipeline.a librkrobot_control.a librkrobot_audio_output.a librkrobot_gst_keyframe.a librkrobot_media_input_gate.a
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ -l:libgstallocators-1.0.so -l:libgstapp-1.0.so -ldl -lpthread -l:libgstvideo-1.0.so -l:libgstbase-1.0.so -l:libgstreamer-1.0.so -l:libgobject-2.0.so -l:libglib-2.0.so -ldl -pthread -Wl,--end-group

monitor_service__monitor_service.cpp.o: monitor_service.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

monitor_service: monitor_service__monitor_service.cpp.o librkrobot_resource_governor.a librkrobot_roi.a librkrobot_detection_worker.a librkrobot_event_recording.a librkrobot_encoded_pool.a librkrobot_gst_stream.a librkrobot_linux_resources.a librkrobot_scene_motion.a librkrobot_object_detector.a librkrobot_detection_postprocess.a librkrobot_rga_preprocessor.a librkrobot_recording_catalog.a librkrobot_recording_storage.a librkrobot_media_capture.a librkrobot_shared_video_encoder.a librkrobot_shared_video.a librkrobot_dma_ipc.a librkrobot_local_socket.a librkvision_camera.a librkrobot_gst_mpp_backend.a librkrobot_media_timeline.a librkrobot_gst_timestamp_guard.a librkrobot_input_timestamp_guard.a librkrobot_shared_audio.a librkrobot_gst_speech_filter.a librkrobot_speech_denoiser.a librkrobot_speech_capture.a librkrobot_speech_vad.a librkrobot_fvad.a librkrobot_pull_graph.a librkrobot_stream_config.a librkrobot_media_pipeline.a librkrobot_control.a librkrobot_audio_output.a librkrobot_gst_keyframe.a librkrobot_media_input_gate.a
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ -l:librga.so -l:libsqlite3.so -l:libQt5Core.so -l:libgstallocators-1.0.so -l:libgstapp-1.0.so -ldl -lpthread -l:libgstvideo-1.0.so -l:libgstbase-1.0.so -l:libgstreamer-1.0.so -l:libgobject-2.0.so -l:libglib-2.0.so -ldl -pthread -Wl,--end-group

display_setup__support_bsp_display_setup.cpp.o: support/bsp/display_setup.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

display_setup: display_setup__support_bsp_display_setup.cpp.o
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ -l:libcrypto.so -l:libdrm.so -ldl -pthread -Wl,--end-group

camera_substreams__camera_substreams.cpp.o: camera_substreams.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

camera_substreams: camera_substreams__camera_substreams.cpp.o librkrobot_shared_video.a librkrobot_gst_stream.a librkrobot_gst_keyframe.a librkrobot_network_rate.a librkrobot_media_capture.a librkrobot_shared_video_encoder.a librkrobot_shared_video.a librkrobot_dma_ipc.a librkrobot_local_socket.a librkvision_camera.a librkrobot_gst_mpp_backend.a librkrobot_pull_graph.a librkrobot_stream_config.a librkrobot_audio_output.a librkrobot_media_timeline.a librkrobot_gst_timestamp_guard.a librkrobot_input_timestamp_guard.a librkrobot_gst_keyframe.a librkrobot_media_pipeline.a librkrobot_control.a librkrobot_shared_audio.a librkrobot_media_input_gate.a librkrobot_gst_speech_filter.a librkrobot_speech_denoiser.a librkrobot_speech_capture.a librkrobot_speech_vad.a librkrobot_fvad.a
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ -l:libgstallocators-1.0.so -l:libgstvideo-1.0.so -l:libgstapp-1.0.so -l:libgstbase-1.0.so -lpthread -l:libgstreamer-1.0.so -l:libgobject-2.0.so -l:libglib-2.0.so -ldl -ldl -pthread -Wl,--end-group

srt_control__srt_control_main.cpp.o: srt_control_main.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

srt_control__srt_control.cpp.o: srt_control.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

srt_control: srt_control__srt_control_main.cpp.o srt_control__srt_control.cpp.o
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ -l:libgstreamer-1.0.so -l:libgobject-2.0.so -l:libglib-2.0.so -lpthread -ldl -pthread -Wl,--end-group

srt_link__srt_link.cpp.o: srt_link.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

srt_link: srt_link__srt_link.cpp.o
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ -lsrt -lpthread -ldl -pthread -Wl,--end-group

srt_direct__srt_direct.cpp.o: srt_direct.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

srt_direct: srt_direct__srt_direct.cpp.o
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ -lsrt -l:libgstapp-1.0.so -l:libgstbase-1.0.so -l:libgstreamer-1.0.so -l:libgobject-2.0.so -l:libglib-2.0.so -lpthread -ldl -pthread -Wl,--end-group

srt_udp_proxy__srt_udp_proxy.cpp.o: srt_udp_proxy.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

srt_udp_proxy: srt_udp_proxy__srt_udp_proxy.cpp.o
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^  -ldl -pthread -Wl,--end-group

k7_signal__k7_signal.cpp.o: k7_signal.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

k7_signal: k7_signal__k7_signal.cpp.o
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ -lssl -lcrypto -lpthread -ldl -pthread -Wl,--end-group

resource_status__resource_status.cpp.o: resource_status.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

resource_status: resource_status__resource_status.cpp.o librkrobot_resource_governor.a librkrobot_linux_resources.a
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^  -ldl -pthread -Wl,--end-group

dma_capture_service__dma_capture_main.cpp.o: dma_capture_main.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

dma_capture_service: dma_capture_service__dma_capture_main.cpp.o librkrobot_shared_video.a librkrobot_dma_ipc.a librkrobot_local_socket.a librkvision_camera.a librkrobot_gst_mpp_backend.a librkrobot_pull_graph.a librkrobot_stream_config.a librkrobot_media_pipeline.a librkrobot_control.a librkrobot_audio_output.a librkrobot_media_timeline.a librkrobot_gst_timestamp_guard.a librkrobot_input_timestamp_guard.a librkrobot_media_input_gate.a
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ -l:libgstallocators-1.0.so -l:libgstvideo-1.0.so -l:libgstapp-1.0.so -l:libgstbase-1.0.so -lpthread -l:libgstreamer-1.0.so -l:libgobject-2.0.so -l:libglib-2.0.so -ldl -pthread -Wl,--end-group

rkcam-memstat__rkcam_memstat.cpp.o: rkcam_memstat.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkcam-memstat: rkcam-memstat__rkcam_memstat.cpp.o
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^  -ldl -pthread -Wl,--end-group

rkcam-trace__rkcam_trace.cpp.o: rkcam_trace.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread   $(INCLUDES) -c $< -o $@

rkcam-trace: rkcam-trace__rkcam_trace.cpp.o
	$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^  -ldl -pthread -Wl,--end-group

moc_%.cpp: %.hpp
	./host/ld-linux-x86-64.so.2 --library-path ./host ./moc -I. -Isdk/qt5 $< -o $@
qrc_qt_video.cpp: qt_video.qrc
	./host/ld-linux-x86-64.so.2 --library-path ./host ./rcc -name qt_video $< -o $@
k7-probe: probe.cpp encoded_pool.cpp
	$(CXX) $(CXXFLAGS) -g0 -std=gnu++17 $(INCLUDES) $^ -L$(MEDIA) $(LDFLAGS) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib -lgstapp-1.0 -lgstreamer-1.0 -lgobject-2.0 -lglib-2.0 -lasound -pthread -o $@
