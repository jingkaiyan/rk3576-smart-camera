# K7 板级支持

此处保留内核、引导、驱动、IQ 和交叉编译支持。当前设备以 [Yocto](../yocto/README.md) 为准。k7-buildroot-toolchain.cmake 指向现有交叉工具链，仍由 make ui-board 使用。早期根文件系统和写卡脚本仅供复现旧 BSP，不能用于覆盖现有 A/B 卡。
