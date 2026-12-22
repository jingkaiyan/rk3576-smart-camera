SUMMARY = "K7 Yocto root filesystem for the validated vendor kernel"
LICENSE = "MIT"
inherit core-image
IMAGE_FEATURES += "ssh-server-openssh"
IMAGE_INSTALL:append = " iproute2 ethtool util-linux e2fsprogs"
IMAGE_FSTYPES = "ext4 tar.xz"
