SUMMARY = "AESD lidar kernel driver (/dev/lidar0)"
DESCRIPTION = "Parses the LDROBOT D500 byte stream fed via write() into \
/dev/lidar0 and exposes assembled scans via a blocking read() and poll(), \
plus GET_STATS/FLUSH over ioctl. Kernel-space counterpart to aesd-lidar-module, \
built against this recipe's same source tree so the two stay in step."

LICENSE = "GPL-2.0-only"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-only;md5=801f80980d171dd6425610833a22dbe6"

SRC_URI = "git://github.com/cu-ecen-aeld/final-project-A-aron2014.git;protocol=https;branch=main"
PV = "0.1.0+git"
# Verified buildable as of this commit (the one that added aesd-lidar-driver/),
# but it predates the 1b.2/1c/1d write()/read()/poll() work done this session.
# Commit + push that work, then bump this to the new commit before building
# the image -- this recipe builds whatever SRCREV points at, not your working tree.
SRCREV = "e2e42719022d1a51f15eb6532c95ea25b7dd6848"

# Point straight at the driver's own subdirectory, the same way
# aesd-lidar_git.bb does for aesd-lidar-module -- not the repo root scull_git.bb
# leaves S at, which has no Makefile of its own at that level.
S = "${UNPACKDIR}/${BP}/aesd-lidar-driver"

inherit module

# The Makefile's own KERNELDIR default (uname -r) means the build host's
# kernel, not the target's; override it so do_compile's recursive
# "$(MAKE) -C $(KERNELDIR) M=$(PWD) modules" lands in the staged target kernel.
EXTRA_OEMAKE += "KERNELDIR=${STAGING_KERNEL_DIR}"

# do_install's "make modules_install" has no matching target in this
# Makefile (it only defines modules/clean) -- go straight at the kernel's
# own generic modules_install rule instead, same fix scull_git.bb applies.
EXTRA_OEMAKE:append:task-install = " -C ${STAGING_KERNEL_DIR} M=${S}"

KERNEL_MODULE_AUTOLOAD += "aesdlidar"
