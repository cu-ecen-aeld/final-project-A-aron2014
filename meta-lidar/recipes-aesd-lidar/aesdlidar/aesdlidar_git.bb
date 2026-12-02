SUMMARY = "AESD lidar kernel driver (/dev/lidar0)"
DESCRIPTION = "Parses the LDROBOT D500 byte stream fed via write() into \
/dev/lidar0 and exposes assembled scans via a blocking read() and poll(), \
plus GET_STATS/FLUSH over ioctl. Kernel-space counterpart to aesd-lidar-module, \
built against this recipe's same source tree so the two stay in step."

LICENSE = "GPL-2.0-only"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-only;md5=801f80980d171dd6425610833a22dbe6"

SRC_URI = "git://github.com/cu-ecen-aeld/final-project-A-aron2014.git;protocol=https;branch=main"
PV = "0.1.0+git"

SRCREV = "b810f444394922ab2f94404526dd2b1c7265ba75"

# Point straight at the driver's own subdirectory, the same way

S = "${UNPACKDIR}/${BP}/aesd-lidar-driver"

inherit module

EXTRA_OEMAKE += "KERNELDIR=${STAGING_KERNEL_DIR}"

EXTRA_OEMAKE:append:task-install = " -C ${STAGING_KERNEL_DIR} M=${S}"

KERNEL_MODULE_AUTOLOAD += "aesdlidar"
