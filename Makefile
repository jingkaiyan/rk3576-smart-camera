BOARD_BUILD_DIR ?= build/control-media-k7
BUILD_DIR ?= build/control-media-host
JOBS ?= 4
UI_BUILD_DIR ?= build/bsp-display-app
UI_BSP_OUTPUT ?= $(CURDIR)/build/bsp-sdk/rootfs-display-out

# Optional native development headers extracted into the project, not the system.
ifneq ($(wildcard build/host-gst-dev/pkgconfig/gstreamer-app-1.0.pc),)
export PKG_CONFIG_PATH := $(CURDIR)/build/host-gst-dev/pkgconfig$(if $(PKG_CONFIG_PATH),:$(PKG_CONFIG_PATH))
endif

.PHONY: all configure test run board ui ui-board clean help check-layout

all: configure
	cmake --build "$(BUILD_DIR)" --parallel $(JOBS)

configure:
	cmake -S . -B "$(BUILD_DIR)" -DCMAKE_BUILD_TYPE=Debug -DRKVISION_SANITIZERS=ON -DRKROBOT_GST_SIMULATION=ON -DRKROBOT_LOCAL_CONTROL=ON

test: all
	ctest --test-dir "$(BUILD_DIR)" --output-on-failure

run: all
	install -d -m 700 "$(BUILD_DIR)/runtime" "$(BUILD_DIR)/recordings"
	python3 "$(BUILD_DIR)/run_host_media.py" "$(BUILD_DIR)/rk3576" --socket "$(abspath $(BUILD_DIR))/runtime/control.sock" --backend recording --artifact-dir "$(abspath $(BUILD_DIR))/recordings"

clean:
	cmake --build "$(BUILD_DIR)" --target clean

check-layout:
	python3 tools/check_layout.py

help:
	@echo 'make check-layout  Check documentation links, CMake paths and Yocto source export'
	@echo 'make       Build the current native C++ host backend'
	@echo 'make test  Build and run tests'
	@echo 'make run   Run the host synthetic audio/video recording service'
	@echo 'make clean Clean CMake targets without deleting the SDK workspace'
	@echo 'make ui    Build the optional native Qt Quick preview'
	@echo 'make ui-board  Cross-compile Qt preview and project EGL bridge'

# User-space ARM64 service; no deployment or flashing is performed by this target.
board:
	cmake -S . -B "$(BOARD_BUILD_DIR)" -DCMAKE_TOOLCHAIN_FILE=tools/k7-toolchain.cmake -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=OFF -DRKROBOT_GST_SIMULATION=OFF -DRKROBOT_RECORDING=ON -DRKROBOT_K7_CAPTURE=ON -DRKROBOT_LOCAL_CONTROL=ON
	cmake --build "$(BOARD_BUILD_DIR)" --parallel $(JOBS)

ui:
	cmake -S . -B build/qt-ui-host -DRKROBOT_QT_UI=ON -DRKROBOT_RECORDING=ON -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=RelWithDebInfo
	cmake --build build/qt-ui-host --target video_ui --parallel $(JOBS)

ui-board:
	cmake -S . -B "$(UI_BUILD_DIR)" -DCMAKE_TOOLCHAIN_FILE=bsp/platform/k7-buildroot-toolchain.cmake -DRKROBOT_BSP_OUTPUT="$(UI_BSP_OUTPUT)" -DRKROBOT_DDS_CONTROL=OFF -DRKROBOT_QT_UI=ON -DRKROBOT_RECORDING=ON -DRKROBOT_K7_CAPTURE=ON -DRKROBOT_QT_EGL_BRIDGE=ON -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=RelWithDebInfo
	cmake --build "$(UI_BUILD_DIR)" --target video_ui --parallel $(JOBS)
