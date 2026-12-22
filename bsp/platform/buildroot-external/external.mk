# Keep MPP diagnostics; the vendor recipe otherwise inserts silent logging patches.
ROCKCHIP_MPP_POST_RSYNC_HOOKS := $(filter-out ROCKCHIP_MPP_REMOVE_NOISY_LOGS,$(ROCKCHIP_MPP_POST_RSYNC_HOOKS))

# This product has one physical camera.
CAMERA_ENGINE_RKAIQ_CONF_OPTS += -DRKAIQ_ENABLE_CAMGROUP=FALSE

# The vendor Buildroot has libsrt but omits the GStreamer SRT dependency/option.
ifeq ($(BR2_PACKAGE_GST1_PLUGINS_BAD)$(BR2_PACKAGE_LIBSRT),yy)
GST1_PLUGINS_BAD_DEPENDENCIES += libsrt
GST1_PLUGINS_BAD_CONF_OPTS += -Dsrt=enabled
# Existing package rules were evaluated before this external file was included.
$(GST1_PLUGINS_BAD_TARGET_CONFIGURE): | libsrt
endif

ifeq ($(BR2_PACKAGE_RK3576_GST_GL_GBM),y)
GST1_PLUGINS_BASE_DEPENDENCIES += libgbm libgudev
GST1_PLUGINS_BASE_CONF_OPTS += -Dgl_winsys=gbm
$(GST1_PLUGINS_BASE_TARGET_CONFIGURE): | libgbm libgudev
endif

ifeq ($(BR2_PACKAGE_GST1_PLUGINS_GOOD_PLUGIN_QMLGL),y)
GST1_PLUGINS_GOOD_DEPENDENCIES += qt5tools
$(GST1_PLUGINS_GOOD_TARGET_CONFIGURE): | qt5tools
endif

# Local-site packages are rsynced instead of passing through normal patch hooks.
# Reset patched SDK sources so repeated syncs reproduce the lifecycle fixes.
define RK3576_PATCH_3A_RESTART
	cp $(CAMERA_ENGINE_RKAIQ_SITE)/rkaiq_3A_server/rkaiq_3A_server.cpp $(@D)/rkaiq_3A_server/rkaiq_3A_server.cpp
	patch -d $(@D) -p1 < $(BR2_EXTERNAL_RK3576_PROJECT_PATH)/../camera/0001-rkaiq-reprepare-after-stream-stop.patch
	patch -d $(@D) -p1 < $(BR2_EXTERNAL_RK3576_PROJECT_PATH)/../../drivers/k7-rkaiq-hdr2-mode.patch
	patch -d $(@D) -p1 < $(BR2_EXTERNAL_RK3576_PROJECT_PATH)/../camera/0003-rkaiq-systemd-ready.patch
	cp $(CAMERA_ENGINE_RKAIQ_SITE)/rkaiq/hwi_c/aiq_ispParamsCvt.c $(@D)/rkaiq/hwi_c/aiq_ispParamsCvt.c
	cp $(CAMERA_ENGINE_RKAIQ_SITE)/rkaiq/hwi_c/aiq_CamHwBase.c $(@D)/rkaiq/hwi_c/aiq_CamHwBase.c
	patch -d $(@D) -p1 < $(BR2_EXTERNAL_RK3576_PROJECT_PATH)/../camera/0002-rkaiq-release-cac-lut.patch
endef
ifeq ($(BR2_PACKAGE_RK3576),y)
CAMERA_ENGINE_RKAIQ_POST_RSYNC_HOOKS += RK3576_PATCH_3A_RESTART
endif
