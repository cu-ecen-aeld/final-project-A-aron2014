# AESD Final Project: D500 Lidar on a Raspberry Pi 4 with ROS 2

A Yocto image for the Raspberry Pi 4 that reads an LDROBOT D500 lidar over USB, publishes `sensor_msgs/LaserScan` on `/scan` with a ROS 2 Lyrical node, and bridges the topic to a PC over Zenoh for viewing in RViz. The repo also contains an experimental Linux kernel driver (`aesdlidar.ko`) that runs the same parser in kernel space.

Project overview: https://github.com/cu-ecen-aeld/final-project-A-aron2014/wiki/Project-Overview

![Architecture](Lidar_Diagram.png)

## Repository layout

| Path | Contents |
| --- | --- |
| `aesd-lidar-module/` | ROS 2 package `aesd_lidar_node`: frame parser, scan assembler, serial reader thread, `lidar_node`, `lidar_dump` test tool |
| `aesd-lidar-driver/` | Out-of-tree kernel module `aesdlidar` (`/dev/lidar0`), experimental |
| `meta-lidar/` | Yocto layer: `aesd-lidar-image` and recipes for the node, kernel module, Zenoh bridge and static IP |
| `meta-aesd/` | Course Yocto layer |
| `bitbake-setup/yocto-ros.conf.json` | Layer and branch configuration for the image |
| `build.sh`, `setup.sh` | Build scripts |

## Hardware

- Raspberry Pi 4 (any RAM size) with a 5 V / 3 A USB-C power supply
- microSD card
- LDROBOT D500 lidar kit (lidar plus CP2102 USB adapter board)
- Ethernet cable from the Pi to the PC
- Optional: 3.3 V USB-to-TTL serial cable for a debug console

## 1. Build

Requirements: a Linux build host with the [Yocto build host packages](https://docs.yoctoproject.org/ref-manual/system-requirements.html) installed, `bitbake-setup` on your `PATH`, plenty of free disk space, and several hours for the first build.

```bash
git clone --recursive https://github.com/cu-ecen-aeld/final-project-A-aron2014.git
cd final-project-A-aron2014
./build.sh
```

`build.sh` does the following:

1. Updates the `assignment-autotest` submodule.
2. On the first run, calls `setup.sh`, which runs `bitbake-setup init` with `bitbake-setup/yocto-ros.conf.json`. This fetches bitbake 2.18 plus the wrynose branches of openembedded-core, meta-yocto, meta-openembedded, meta-raspberrypi and meta-ros into `bitbake-builds/yocto-ros-final-project/`.
3. Sources the build environment and runs `bitbake aesd-lidar-image` for `MACHINE = raspberrypi4-64` with `DISTRO = ros2`.

To share downloads and sstate between builds, export `DL_DIR` and `SSTATE_DIR` before running `build.sh`.

The SD card image is written to:

```
bitbake-builds/yocto-ros-final-project/build/tmp/deploy/images/raspberrypi4-64/aesd-lidar-image-raspberrypi4-64.rootfs.wic.bz2
```

## 2. Flash the SD card

1. Copy the `.wic.bz2` file (or a decompressed `.wic`) to the machine you flash from.
2. Open [balenaEtcher](https://etcher.balena.io/).
3. Choose **Flash from file** and select the image. Etcher accepts the compressed `.wic.bz2` directly.
4. Choose **Select target**, pick the SD card, and click **Flash!**.
5. When Etcher finishes and validates, eject the card and put it in the Pi.

## 3. Wiring

| From | To | Notes |
| --- | --- | --- |
| D500 lidar cable | D500 USB adapter board | Use the cable that comes with the kit |
| USB adapter board | Any Pi USB port | Appears as `/dev/ttyUSB0` (cp210x driver, 230400 baud). Also powers the lidar |
| Pi Ethernet port | PC Ethernet port | Direct cable or through a switch |
| PC wired interface | Static IP `10.10.30.x/24` | The Pi is fixed at `10.10.30.40/24`. Use any other address in the subnet on the PC, for example `10.10.30.1` |
| Optional: Pi GPIO 14 (pin 8, TX), GPIO 15 (pin 10, RX), GND (pin 6) | USB-to-TTL cable RX, TX, GND | Kernel console and login at 115200 baud. Use 3.3 V logic only |

To use a different Pi address, set `LIDAR_ETH0_ADDRESS` (and optionally `LIDAR_ETH0_GATEWAY`, `LIDAR_ETH0_DNS`) in your build configuration and rebuild.

## 4. Run

### On the Pi

The image starts everything at boot through systemd:

- `aesd-lidar.service` runs `ros2 launch aesd_lidar_node lidar.launch.py` and restarts it if the lidar is unplugged.
- `zenoh-bridge-ros2dds.service` runs the Zenoh bridge in router mode on TCP port 7447.

Log in and check that data is flowing:

```bash
ssh root@10.10.30.40          # password: root (development image only)
systemctl status aesd-lidar zenoh-bridge-ros2dds
journalctl -u aesd-lidar -n 20

. /opt/ros/lyrical/setup.sh
ros2 topic hz /scan
ros2 topic echo /scan --once
```

Node parameters live in `aesd-lidar-module/config/lidar.yaml`:

| Parameter | Default | Meaning |
| --- | --- | --- |
| `port` | `/dev/ttyUSB0` | Serial device |
| `frame_id` | `laser` | TF frame of the scan |
| `topic` | `scan` | Output topic |
| `beams` | `500` | Bins per rotation (0.72° each) |
| `range_min` / `range_max` | `0.03` / `12.0` | Meters |
| `source` | `ttyUSB0` | `lidar0` reads scans from the kernel driver instead (experimental) |

### Testing without ROS

`lidar_dump` checks the serial link, parser and scan rate on their own:

```bash
systemctl stop aesd-lidar
/opt/ros/lyrical/lib/aesd_lidar_node/lidar_dump /dev/ttyUSB0 10   # live port for 10 s
systemctl start aesd-lidar
```

It prints the scan rate, points per scan and CRC errors every second. You can also replay a raw capture:

```bash
stty -F /dev/ttyUSB0 230400 raw -echo
timeout 10 cat /dev/ttyUSB0 > capture.bin
/opt/ros/lyrical/lib/aesd_lidar_node/lidar_dump capture.bin
```

### On the PC

1. Run a Zenoh bridge that connects to the Pi:
   ```bash
   zenoh-bridge-ros2dds -e tcp/10.10.30.40:7447
   ```
   Running it in Docker works too, as long as it shares a network with the ROS 2 container.
2. In a ROS 2 environment on the same machine (or the same Docker network), check the topic with `ros2 topic list` and `ros2 topic hz /scan`.
3. Open RViz, set **Fixed Frame** to `laser`, add a **LaserScan** display on `/scan`, and set its reliability to **Best Effort**. The node publishes with sensor-data QoS.

## Kernel driver (experimental)

`aesdlidar.ko` is built into the image and loaded at boot. It registers `/dev/lidar0` and a tty line discipline (number 29, `N_DEVELOPMENT`). With `source: lidar0`, the node attaches the line discipline to the serial port and reads one assembled scan per `read()` from `/dev/lidar0`. `ioctl` provides `LIDAR_IOC_GET_STATS` and `LIDAR_IOC_FLUSH` (see `aesd-lidar-driver/lidar_ioctl.h`).

This path does not yet deliver scans end to end, so the default configuration uses the userspace parser. To check the driver:

```bash
lsmod | grep aesdlidar
ls -l /dev/lidar0
cat /proc/tty/ldiscs          # expect: aesdlidar 29
```

To build it by hand against a kernel source tree:

```bash
cd aesd-lidar-driver
make KERNELDIR=/path/to/kernel/build
```
