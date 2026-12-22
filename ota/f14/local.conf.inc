# Add meta-rauc (scarthgap d63878f20eba7a85ecf53566e7a3377e78bb46ac) to BBLAYERS.
DISTRO_FEATURES:append = " rauc"
PACKAGECONFIG:pn-rauc = "nocreate"
RRECOMMENDS:remove:pn-rauc = "rauc-mark-good"
PACKAGECONFIG:pn-squashfs-tools = "gzip xz reproducible"
PACKAGECONFIG:pn-squashfs-tools-native = "gzip xz reproducible"
