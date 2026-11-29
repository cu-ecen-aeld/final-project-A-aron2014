SUMMARY = "Zenoh bridge for ROS 2 with a DDS RMW"
DESCRIPTION = "Prebuilt standalone zenoh-bridge-ros2dds binary from the upstream \
release (no Rust toolchain needed in this image). Translates between local DDS \
traffic and Zenoh so ROS 2 nodes need no changes; runs in router mode by default, \
listening on tcp/0.0.0.0:7447 for the PC-side bridge to connect to."
HOMEPAGE = "https://github.com/eclipse-zenoh/zenoh-plugin-ros2dds"

LICENSE = "EPL-2.0 | Apache-2.0"
# Upstream ships only a zip of binaries for this release, no source or
# LICENSE file to check against, so point at the common-licenses copies.
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/EPL-2.0;md5=2dd765ca47a05140be15ebafddbeadfe \
                     file://${COMMON_LICENSE_DIR}/Apache-2.0;md5=89aea4e17d99a7cacdbeed46a0096b10"

# "standalone" bundles the ros2dds plugin statically into the zenoh-bridge-ros2dds
# executable (verified by running it under qemu-aarch64-static: it logs
# 'Successfully started plugin ros2dds from "__static_lib__"'), so the
# companion libzenoh_plugin_ros2dds.so in the zip is not needed here.
SRC_URI = "https://github.com/eclipse-zenoh/zenoh-plugin-ros2dds/releases/download/${PV}/zenoh-plugin-ros2dds-${PV}-aarch64-unknown-linux-gnu-standalone.zip;subdir=${BPN}-${PV} \
           file://zenoh-bridge-ros2dds.service"
SRC_URI[sha256sum] = "af4ee9ee4b442a88dcff9051c56ff853025efbaf6ffb8405f7bc24a761b7b9da"

# aarch64-only prebuilt binary: do not inherit allarch.
do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -d ${D}${bindir}
    install -m 0755 ${UNPACKDIR}/${BPN}-${PV}/zenoh-bridge-ros2dds ${D}${bindir}/

    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${UNPACKDIR}/zenoh-bridge-ros2dds.service ${D}${systemd_system_unitdir}/
}

inherit systemd
SYSTEMD_SERVICE:${PN} = "zenoh-bridge-ros2dds.service"
