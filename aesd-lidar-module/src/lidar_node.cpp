// ROS 2 driver node for the LDROBOT D500 lidar.
//Data path: UART -> reader pthread -> ring buffer -> this node's worker
//thread -> ld_parser -> ld_scan -> LaserScan per scan.

#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "rclcpp/rclcpp.hpp"
#include "sensor_msgs/msg/laser_scan.hpp"

#include "ld_lidar.h"
#include "serial_reader.h"
#include "lidar_ioctl.h" // ABI shared with the kernel module's /dev/lidar0

namespace
{
constexpr double kTwoPi = 2.0 * M_PI;
constexpr int kTiocSetD = 0x5423;
constexpr int kNTty = 0;
constexpr int kNDevelopment = 29;

//retry if we get an EINTR
int set_ldisc_ioctl(int fd, int ldisc)
{
  int n = ldisc;
  int ret;
  do {
    ret = ::ioctl(fd, kTiocSetD, &n);
  } while (ret != 0 && errno == EINTR);
  return ret;
}
}

class LidarNode : public rclcpp::Node
{
public:
  LidarNode()
  : Node("lidar_node")
  {
    port_ = declare_parameter<std::string>("port", "/dev/ttyUSB0");
    frame_id_ = declare_parameter<std::string>("frame_id", "laser");
    const auto topic = declare_parameter<std::string>("topic", "/scan");
    beams_ = declare_parameter<int>("beams", 500);
    range_min_ = declare_parameter<double>("range_min", 0.03);
    range_max_ = declare_parameter<double>("range_max", 12.0);

    source_ = declare_parameter<std::string>("source", "ttyUSB0");

    if (beams_ < 1) {
      throw std::invalid_argument("parameter 'beams' must be at least 1");
    }
    if (source_ != "ttyUSB0" && source_ != "lidar0") {
      throw std::invalid_argument("parameter 'source' must be 'ttyUSB0' or 'lidar0'");
    }

    publisher_ = create_publisher<sensor_msgs::msg::LaserScan>(
      topic, rclcpp::SensorDataQoS());

    if (source_ == "lidar0") {
      // Keep this fd open for the node's whole lifetime
      tty_fd_ = ::open(port_.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
      bool attached = false;
      if (tty_fd_ >= 0) {
        attached = set_ldisc_ioctl(tty_fd_, kNDevelopment) == 0;
      }
      if (!attached) {
        const int saved_errno = errno;
        RCLCPP_WARN(
          get_logger(), "failed to attach line discipline to %s (%s), falling back to ttyUSB0 parsing",
          port_.c_str(), std::strerror(saved_errno));
        if (tty_fd_ >= 0) {
          ::close(tty_fd_);
          tty_fd_ = -1;
        }
        source_ = "ttyUSB0";
      } else {
        lidar_fd_ = ::open("/dev/lidar0", O_RDONLY);
        if (lidar_fd_ < 0) {
          const int saved_errno = errno;
          RCLCPP_WARN(
            get_logger(), "failed to open /dev/lidar0 (%s), falling back to ttyUSB0 parsing",
            std::strerror(saved_errno));
          set_ldisc_ioctl(tty_fd_, kNTty); // undo the attach above before falling back
          ::close(tty_fd_);
          tty_fd_ = -1;
          source_ = "ttyUSB0";
        } else {
          RCLCPP_INFO(
            get_logger(), "reading /dev/lidar0 (kernel-parsed), publishing %s (frame %s)",
            publisher_->get_topic_name(), frame_id_.c_str());
        }
      }
    }

    if (source_ != "lidar0") {
      ld_parser_init(&parser_);
      ld_scan_init(&assembler_);

      reader_ = serial_reader_open(port_.c_str());
      if (reader_ == nullptr) {
        throw std::runtime_error(
                "cannot open " + port_ + ": " + std::strerror(errno));
      }

      RCLCPP_INFO(
        get_logger(), "reading %s at %d baud, publishing %s (frame %s)",
        port_.c_str(), LD_DEFAULT_BAUD, publisher_->get_topic_name(),
        frame_id_.c_str());
    }

    running_ = true;
    worker_ = std::thread(&LidarNode::run, this);
  }

  ~LidarNode() override
  {
    running_ = false;
    if (worker_.joinable()) {
      worker_.join();
    }
    if (source_ == "lidar0") {
      if (lidar_fd_ >= 0) {
        ::close(lidar_fd_);
      }
      if (tty_fd_ >= 0) {
        set_ldisc_ioctl(tty_fd_, kNTty);
        ::close(tty_fd_);
      }
    } else {
      serial_reader_close(reader_);
    }
  }

private:
  void run()
  {
    if (source_ == "lidar0") {
      run_lidar0();
    } else {
      run_ttyusb();
    }
  }

  void run_ttyusb()
  {
    uint8_t buf[512];

    while (running_ && rclcpp::ok()) {
      const ssize_t n = serial_reader_read(reader_, buf, sizeof(buf), 100);
      if (n < 0) {
        RCLCPP_FATAL(get_logger(), "serial port %s failed, shutting down", port_.c_str());
        rclcpp::shutdown();
        return;
      }
      if (n > 0) {
        ld_parser_feed(&parser_, buf, static_cast<size_t>(n), &LidarNode::frame_trampoline, this);
      }
    }
  }

  void run_lidar0()
  {
    struct lidar_scan scan;

    while (running_ && rclcpp::ok()) {
      struct pollfd pfd = {lidar_fd_, POLLIN, 0};
      const int pr = ::poll(&pfd, 1, 100); // 100ms, same cadence as run_ttyusb's timeout
      if (pr < 0) {
        RCLCPP_FATAL(get_logger(), "poll on /dev/lidar0 failed, shutting down");
        rclcpp::shutdown();
        return;
      }
      if (pr == 0 || !(pfd.revents & POLLIN)) {
        continue; // nothing ready yet, check running_/rclcpp::ok() and retry
      }
      const ssize_t n = ::read(lidar_fd_, &scan, sizeof(scan));
      if (n < 0) {
        RCLCPP_FATAL(get_logger(), "read from /dev/lidar0 failed, shutting down");
        rclcpp::shutdown();
        return;
      }
      if (n != static_cast<ssize_t>(sizeof(scan))) {
        continue; // short read: shouldn't happen, device always returns one full scan
      }
      scans_++;
      dropped_points_ += scan.dropped;
      publish_kernel_scan(scan);
    }
  }

  static void frame_trampoline(const ld_frame_t * frame, void * ctx)
  {
    static_cast<LidarNode *>(ctx)->on_frame(*frame);
  }

  void on_frame(const ld_frame_t & frame)
  {
    if (!ld_scan_add_frame(&assembler_, &frame, &completed_)) {
      return;
    }
    scans_++;
    dropped_points_ += completed_.dropped;
    if (completed_.complete) {
      publish_scan(completed_);
    }
  }

  void publish_scan(const ld_scan_t & scan)
  {
    const auto beams = static_cast<size_t>(beams_);
    const double increment = kTwoPi / static_cast<double>(beams);
    const double scan_time = scan.speed_dps > 0 ? 360.0 / scan.speed_dps : 0.1;

    sensor_msgs::msg::LaserScan msg;
    msg.header.stamp = now() - rclcpp::Duration::from_seconds(scan_time);
    msg.header.frame_id = frame_id_;
    msg.angle_min = 0.0f;
    msg.angle_max = static_cast<float>(kTwoPi - increment);
    msg.angle_increment = static_cast<float>(increment);
    msg.scan_time = static_cast<float>(scan_time);
    msg.time_increment = 0.0f;
    msg.range_min = static_cast<float>(range_min_);
    msg.range_max = static_cast<float>(range_max_);
    msg.ranges.assign(beams, std::numeric_limits<float>::quiet_NaN());
    msg.intensities.assign(beams, 0.0f);
    for (size_t i = 0; i < scan.count; i++) {
      const ld_scan_point_t & pt = scan.pts[i];
      if (pt.distance_mm == 0) {
        continue;
      }
      const double lidar_angle = pt.angle_cdeg * (M_PI / 18000.0);
      const double ros_angle = std::fmod(kTwoPi - lidar_angle, kTwoPi);
      const size_t index = static_cast<size_t>(std::lround(ros_angle / increment)) % beams;
      const float range = pt.distance_mm * 0.001f;
      if (std::isnan(msg.ranges[index]) || range < msg.ranges[index]) {
        msg.ranges[index] = range;
        msg.intensities[index] = static_cast<float>(pt.intensity);
      }
    }

    publisher_->publish(msg);
    log_stats();
  }

  // Mirrors publish_scan() but reads from kernel module lidar0
  void publish_kernel_scan(const struct lidar_scan & scan)
  {
    const auto beams = static_cast<size_t>(beams_);
    const double increment = kTwoPi / static_cast<double>(beams);
    const double scan_time = scan.speed_dps > 0 ? 360.0 / scan.speed_dps : 0.1;

    sensor_msgs::msg::LaserScan msg;
    msg.header.stamp = now() - rclcpp::Duration::from_seconds(scan_time);
    msg.header.frame_id = frame_id_;
    msg.angle_min = 0.0f;
    msg.angle_max = static_cast<float>(kTwoPi - increment);
    msg.angle_increment = static_cast<float>(increment);
    msg.scan_time = static_cast<float>(scan_time);
    msg.time_increment = 0.0f;
    msg.range_min = static_cast<float>(range_min_);
    msg.range_max = static_cast<float>(range_max_);
    msg.ranges.assign(beams, std::numeric_limits<float>::quiet_NaN());
    msg.intensities.assign(beams, 0.0f);
    for (uint32_t i = 0; i < scan.count; i++) {
      const struct lidar_point & pt = scan.pts[i];
      if (pt.distance_mm == 0) {
        continue;
      }
      const double lidar_angle = pt.angle_cdeg * (M_PI / 18000.0);
      const double ros_angle = std::fmod(kTwoPi - lidar_angle, kTwoPi);
      const size_t index = static_cast<size_t>(std::lround(ros_angle / increment)) % beams;
      const float range = pt.distance_mm * 0.001f;
      if (std::isnan(msg.ranges[index]) || range < msg.ranges[index]) {
        msg.ranges[index] = range;
        msg.intensities[index] = static_cast<float>(pt.intensity);
      }
    }

    publisher_->publish(msg);
    log_kernel_stats();
  }

  void log_stats()
  {
    struct serial_reader_stats serial {};
    serial_reader_get_stats(reader_, &serial);

    RCLCPP_INFO_THROTTLE(
      get_logger(), *get_clock(), 60000,
      "scans=%u frames=%u crc_errors=%u bytes_discarded=%u dropped_points=%u overrun_bytes=%llu",
      scans_, parser_.stats.frames_ok, parser_.stats.crc_errors,
      parser_.stats.bytes_discarded, dropped_points_,
      static_cast<unsigned long long>(serial.overrun_bytes));
  }

  void log_kernel_stats()
  {
    struct lidar_stats stats {};
    if (::ioctl(lidar_fd_, LIDAR_IOC_GET_STATS, &stats) < 0) {
      return;
    }
    RCLCPP_INFO_THROTTLE(
      get_logger(), *get_clock(), 60000,
      "scans=%u frames=%u crc_errors=%u bytes_discarded=%u dropped_points=%u scans_dropped=%u",
      scans_, stats.frames_ok, stats.crc_errors,
      stats.bytes_discarded, dropped_points_, stats.scans_dropped);
  }

  std::string port_;
  std::string frame_id_;
  std::string source_;
  int64_t beams_{500};
  double range_min_{0.03};
  double range_max_{12.0};

  rclcpp::Publisher<sensor_msgs::msg::LaserScan>::SharedPtr publisher_;
  struct serial_reader * reader_{nullptr};
  int lidar_fd_{-1};
  int tty_fd_{-1}; // held open for source_=="lidar0"'s whole lifetime, see constructor
  ld_parser_t parser_ {};
  ld_scan_assembler_t assembler_ {};
  ld_scan_t completed_ {};
  uint32_t scans_{0};
  uint32_t dropped_points_{0};
  std::atomic<bool> running_{false};
  std::thread worker_;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  int rc = 0;
  try {
    rclcpp::spin(std::make_shared<LidarNode>());
  } catch (const std::exception & e) {
    RCLCPP_FATAL(rclcpp::get_logger("lidar_node"), "%s", e.what());
    rc = 1;
  }
  rclcpp::shutdown();
  return rc;
}
