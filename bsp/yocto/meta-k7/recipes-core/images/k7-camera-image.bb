require k7-base-image.bb
SUMMARY = "K7 camera E2 native application image with pinned vendor media libraries"
IMAGE_INSTALL:append = " k7-runtime alsa-utils-aplay alsa-utils-alsactl"
IMAGE_FEATURES += "allow-root-login"
IMAGE_INSTALL:append = " k7-config"
inherit extrausers
EXTRA_USERS_PARAMS = "usermod -p '\$6\$fvp7PbxWtNUtcqri\$ssPBw3r7oVPC4IfjDWRNMptjuUMJUTCDstJfzVKfmVYyAZP.nhwq9cK94y9GCjA0A7TVaRKPnHCXjfNcC8fW20' root;"
IMAGE_INSTALL:append = " dbus systemd"
IMAGE_ROOTFS_EXTRA_SPACE = "524288"

IMAGE_INSTALL:append = " sudo e2fsprogs-resize2fs e2fsprogs-tune2fs"
EXTRA_USERS_PARAMS:append = " usermod -p '\$6\$ETkItJpikjkzBhL.\$9bTIFaQM8sI20ZUWQbBNeE2xbIhNfF5ARcueoIabjawDm80LTr27VkhReYXt7f6fv9fwb8E89tY1M/ONkpe4x1' jky;"

IMAGE_INSTALL:append = " rkmon"

IMAGE_INSTALL:append = " k7-uplink"

# Camera topology and V4L2 inspection tools.
IMAGE_INSTALL:append = " media-ctl v4l-utils"

# Permit the operator to inspect camera devices without root.
EXTRA_USERS_PARAMS:append = " usermod -a -G video jky;"
