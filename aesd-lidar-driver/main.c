/**
 * @file aesdlidar.c
 * @brief Functions and data related to the AESD lidar driver implementation
 *
 * Based on the implementation of the "scull" device driver, found in
 * Linux Device Drivers example code.
 * As well as Dan Walkes' aesdchar.c implementation for assignment 9.
 * @author Aaron Pineda
 * @date 2026-11-24
 * 
 *
 */

#include <linux/module.h>
#include <linux/init.h>
#include <linux/printk.h>
#include <linux/types.h>
#include <linux/cdev.h>
#include <linux/fs.h> // file_operations
#include <linux/slab.h> //for kmalloc and krealloc and kfree
#include <linux/uaccess.h> //for copy_to_user and copy_from_user
#include <linux/string.h> //memchr access
#include <linux/wait.h> //for wait_event_interruptible/wake_up_interruptible
#include <linux/ktime.h> //for ktime_get_ns
#include <linux/poll.h> //for poll_wait
#include <linux/tty.h> //for tty_ldisc_ops, N_DEVELOPMENT

#include "aesdchar.h"
#include "lidar_ioctl.h"
#include "aesd-circular-buffer.h"

int aesd_major =   0; // use dynamic major
int aesd_minor =   0;

MODULE_AUTHOR("Aaron Pineda"); 
MODULE_LICENSE("Dual BSD/GPL");

struct aesd_dev aesd_device;
static struct class *lidar_class;
static struct device *lidar_dev;

static char *lidar_devnode(const struct device *dev, umode_t *mode)
{
    if (mode)
        *mode = 0444; //make this read only since we are reading from a sensor.
    return NULL;
}

//Converts an assembled ld_scan_t into the struct lidar_scan ABI the ioctl interface exposes.
static void aesd_scan_to_lidar_scan(const ld_scan_t *in, struct lidar_scan *out)
{
    size_t i, n = in->count;
    if (n > LIDAR_MAX_POINTS)
        n = LIDAR_MAX_POINTS;

    memset(out, 0, sizeof(*out));
    out->timestamp_ns = ktime_get_ns();
    out->count   = (uint32_t)n;
    out->dropped = in->dropped;
    out->speed_dps = in->speed_dps;

    for (i = 0; i < n; i++) {
        out->pts[i].angle_cdeg  = in->pts[i].angle_cdeg;
        out->pts[i].distance_mm = in->pts[i].distance_mm;
        out->pts[i].intensity   = in->pts[i].intensity;
    }
}

//ld_parser_feed's frame callback runs under dev->lock so touching dev->assembler/scan_queue here
//needs no extra locking of its own.
static void aesd_frame_cb(const ld_frame_t *frame, void *ctx)
{
    struct aesd_dev *dev = ctx;

    if (!ld_scan_add_frame(&dev->assembler, frame, &dev->scan_scratch))
        return; //scan not finished yet

    if (!dev->scan_scratch.complete)
        return; //the very first scan straddles an unknown rotation start; discard it

    if (dev->scan_count == LIDAR_SCAN_QUEUE_LEN) {
        //queue full: drop the oldest so the newest scan always lands
        dev->scan_tail = (dev->scan_tail + 1) % LIDAR_SCAN_QUEUE_LEN;
        dev->scan_count--;
        dev->scans_dropped++;
    }

    aesd_scan_to_lidar_scan(&dev->scan_scratch, &dev->scan_queue[dev->scan_head]);
    dev->scan_head = (dev->scan_head + 1) % LIDAR_SCAN_QUEUE_LEN;
    dev->scan_count++;
    dev->scans++;

    wake_up_interruptible(&dev->scan_waitq);
}

static long aesd_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
    struct lidar_stats sensor_stats;

    if( _IOC_TYPE(cmd)!=LIDAR_IOC_MAGIC || _IOC_NR(cmd)>LIDAR_IOC_MAXNR)
        return -ENOTTY;
    switch(cmd){
        case LIDAR_IOC_GET_STATS:
            {
                struct aesd_dev *dev = filp->private_data;
                memset(&sensor_stats,0, sizeof(sensor_stats));
                if (mutex_lock_interruptible(&dev->lock))
                    return -ERESTARTSYS;
                sensor_stats.frames_ok       = dev->parser.stats.frames_ok;
                sensor_stats.crc_errors      = dev->parser.stats.crc_errors;
                sensor_stats.bytes_discarded = dev->parser.stats.bytes_discarded;
                sensor_stats.scans           = dev->scans;
                sensor_stats.scans_dropped   = dev->scans_dropped;
                mutex_unlock(&dev->lock);
            }
            if(copy_to_user((void __user *)arg, &sensor_stats, sizeof(sensor_stats)))
                return -EFAULT;
            return 0;
        case LIDAR_IOC_FLUSH:
            //Flush the circular buffer and reset the partial write buffer
            {
                struct aesd_dev *dev = filp->private_data;
                if (mutex_lock_interruptible(&dev->lock))
                    return -ERESTARTSYS;
                aesd_circular_buffer_init(&dev->buffer);
                kfree(dev->partial.buffptr);
                dev->partial.buffptr=NULL;
                dev->partial.size=0;

                ld_scan_init(&dev->assembler);
                dev->scan_head = dev->scan_tail = dev->scan_count = 0;

                mutex_unlock(&dev->lock);
                return 0;
            }
        
        default:
            return -ENOTTY; 
    }
}

static int aesd_open(struct inode *inode, struct file *filp)
{
    PDEBUG("open");
    /**
     * TODO: handle open
     */
    struct aesd_dev *dev;

    dev = container_of(inode->i_cdev,struct aesd_dev, cdev);
    filp->private_data = dev;

    //read() now hands back fixed-size struct lidar_scan records from a
    //queue, not an offset-addressable byte stream
    return nonseekable_open(inode, filp);
}

static int aesd_release(struct inode *inode, struct file *filp)
{
    PDEBUG("release");
    /**
     * TODO: handle release
     */
    //nothing to release here 
    return 0;
}

static ssize_t aesd_read(struct file *filp, char __user *buf, size_t count,
                loff_t *f_pos)
{
    struct aesd_dev *dev = filp->private_data;
    ssize_t retval;

    PDEBUG("read %zu bytes with offset %lld",count,*f_pos);

    //one struct lidar_scan per call, nothing partial: a short caller
    //buffer is a usage error, not something to split across calls.
    if (count < sizeof(struct lidar_scan))
        return -EINVAL;

    if (mutex_lock_interruptible(&dev->lock))
        return -ERESTARTSYS;

    while (dev->scan_count == 0) {
        mutex_unlock(&dev->lock);
        if (filp->f_flags & O_NONBLOCK)
            return -EAGAIN;
        PDEBUG("\"%s\" reading: going to sleep\n", current->comm);
        if (wait_event_interruptible(dev->scan_waitq, dev->scan_count != 0))
            return -ERESTARTSYS; //signal: let the fs layer handle it
        if (mutex_lock_interruptible(&dev->lock))
            return -ERESTARTSYS;
    }

    if (copy_to_user(buf, &dev->scan_queue[dev->scan_tail], sizeof(struct lidar_scan))) {
        mutex_unlock(&dev->lock);
        return -EFAULT;
    }
    dev->scan_tail = (dev->scan_tail + 1) % LIDAR_SCAN_QUEUE_LEN;
    dev->scan_count--;
    retval = sizeof(struct lidar_scan);

    mutex_unlock(&dev->lock);
    return retval;
}

static ssize_t aesd_write(struct file *filp, const char __user *buf, size_t count,
                loff_t *f_pos)
{
    ssize_t retval;
    struct aesd_dev *dev = filp->private_data;
    uint8_t *kbuf;

    PDEBUG("write %zu bytes with offset %lld",count,*f_pos);

    if(count==0)
	    return 0;

    //bounce buffer: ld_parser_feed walks this byte-by-byte and updates
    //dev->parser's own internal state (buf/len/stats) itself.
    kbuf = kmalloc(count, GFP_KERNEL);
    if(!kbuf)
	    return -ENOMEM;

    if(copy_from_user(kbuf, buf, count)){
	    kfree(kbuf);
	    return -EFAULT;
    }

    if(mutex_lock_interruptible(&dev->lock)){
	    kfree(kbuf);
	    return -ERESTARTSYS;
    }

    ld_parser_feed(&dev->parser, kbuf, count, aesd_frame_cb, dev);
    retval=count;

    mutex_unlock(&dev->lock);
    kfree(kbuf);
    return retval;
}

//Inspiration taken from scull_p_poll() from scullp example code
static __poll_t aesd_scan_poll(struct file *filp, poll_table *wait){
    struct aesd_dev *dev = filp->private_data;
    __poll_t mask = 0;
    mutex_lock(&dev->lock);
    poll_wait(filp, &dev->scan_waitq, wait);
    if(dev->scan_count !=0)
        mask |= POLLIN | POLLRDNORM; //readable
    mutex_unlock(&dev->lock);
    return mask;
}

struct file_operations aesd_fops = {
    .owner =    THIS_MODULE,
    .read =     aesd_read,
    .write =    aesd_write,
    .open =     aesd_open,
    .release =  aesd_release,

    .unlocked_ioctl = aesd_ioctl,//adding ioctl to the file operations
    .poll = aesd_scan_poll, //adding poll to the file operations
};

//Here Kernel owns the UART directly, replacing the `cat ttyUSB0 > lidar0` feeder. 
//Only one tty is ever expected attached at a time, so reusing the
//single global aesd_device (same as the chardev)
static int aesd_ldisc_open(struct tty_struct *tty)
{
    tty->disc_data = &aesd_device;
    tty->receive_room = 65536;
    return 0;
}

static void aesd_ldisc_close(struct tty_struct *tty)
{
    tty->disc_data = NULL;
}

//Called directly from the tty layer as bytes arrive off the UART
//Replaces aesd_write() as the real feeder. Otherwise Similar
static void aesd_ldisc_receive_buf(struct tty_struct *tty, const u8 *cp,
                const u8 *fp, size_t count)
{
    struct aesd_dev *dev = tty->disc_data;

    if (!dev)
        return;

    mutex_lock(&dev->lock);
    ld_parser_feed(&dev->parser, cp, count, aesd_frame_cb, dev);
    mutex_unlock(&dev->lock);
}

static struct tty_ldisc_ops aesd_ldisc_ops = {
    .owner       = THIS_MODULE,
    .num         = N_DEVELOPMENT,
    .name        = "aesdlidar",
    .open        = aesd_ldisc_open,
    .close       = aesd_ldisc_close,
    .receive_buf = aesd_ldisc_receive_buf,
};

static int aesd_setup_cdev(struct aesd_dev *dev)
{
    int err, devno = MKDEV(aesd_major, aesd_minor);

    cdev_init(&dev->cdev, &aesd_fops);
    dev->cdev.owner = THIS_MODULE;
    dev->cdev.ops = &aesd_fops;
    err = cdev_add (&dev->cdev, devno, 1);
    if (err) {
        printk(KERN_ERR "Error %d adding aesd cdev", err);
    }

    return err;
}

static int aesd_init_module(void)
{
    dev_t dev = 0;
    int result;

    result = alloc_chrdev_region(&dev, aesd_minor, 1,
            "aesdlidar");
    aesd_major = MAJOR(dev);
    if (result < 0) {
        printk(KERN_WARNING "Can't get major %d\n", aesd_major);
        return result;
    }
    memset(&aesd_device,0,sizeof(struct aesd_dev));

    /**
     * TODO: initialize the AESD specific portion of the device
     */
    aesd_circular_buffer_init(&aesd_device.buffer);
    ld_parser_init(&aesd_device.parser);
    ld_scan_init(&aesd_device.assembler);
    init_waitqueue_head(&aesd_device.scan_waitq);
    mutex_init(&aesd_device.lock);
    result=aesd_setup_cdev(&aesd_device);
    if( result ) {
        goto fail;
    }

    lidar_class = class_create("aesdlidar");
    if(IS_ERR(lidar_class)){
        result=PTR_ERR(lidar_class);
        goto fail_cdev;
    }
    lidar_class->devnode=lidar_devnode;

    lidar_dev = device_create(lidar_class, NULL, dev, NULL, "lidar0");
    if(IS_ERR(lidar_dev)){
        result=PTR_ERR(lidar_dev);
        goto fail_class;
    }

    result = tty_register_ldisc(&aesd_ldisc_ops);
    if (result) {
        printk(KERN_ERR "Error %d registering aesdlidar line discipline", result);
        goto fail_device;
    }
    return 0;

fail_device:
    device_destroy(lidar_class, dev);
fail_class:
    class_destroy(lidar_class);
fail_cdev:
    cdev_del(&aesd_device.cdev);
fail:
    unregister_chrdev_region(dev, 1);
    return result;
}

static void aesd_cleanup_module(void)
{
    dev_t devno = MKDEV(aesd_major, aesd_minor);
    
    uint8_t index;
    /**
     * TODO: cleanup AESD specific poritions here as necessary
     */
    struct aesd_buffer_entry *entry;

    tty_unregister_ldisc(&aesd_ldisc_ops);

    device_destroy(lidar_class, devno);
    class_destroy(lidar_class);
    cdev_del(&aesd_device.cdev);

    AESD_CIRCULAR_BUFFER_FOREACH(entry, &aesd_device.buffer, index)
    {
		    kfree(entry->buffptr);
    }

    kfree(aesd_device.partial.buffptr);
    mutex_destroy(&aesd_device.lock);

    unregister_chrdev_region(devno, 1);
}

module_init(aesd_init_module);
module_exit(aesd_cleanup_module);
