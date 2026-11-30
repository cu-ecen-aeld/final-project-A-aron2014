/*
 * aesdchar.h
 *
 *  Created on: Oct 23, 2019
 *      Author: Dan Walkes
 */
#include <linux/cdev.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include "aesd-circular-buffer.h"
#include "ld_lidar.h"
#include "lidar_ioctl.h"



#ifndef AESD_CHAR_DRIVER_AESDCHAR_H_
#define AESD_CHAR_DRIVER_AESDCHAR_H_

// Fixed-depth ring of assembled scans 
#define LIDAR_SCAN_QUEUE_LEN 4

#define AESD_DEBUG 0  //Remove comment on this line to enable debug

#undef PDEBUG             // undef it, just in case
#ifdef AESD_DEBUG
#  ifdef __KERNEL__
     /* This one if debugging is on, and kernel space */
#    define PDEBUG(fmt, args...) printk( KERN_DEBUG "aesdchar: " fmt, ## args)
#  else
     /* This one for user space */
#    define PDEBUG(fmt, args...) fprintf(stderr, fmt, ## args)
#  endif
#else
#  define PDEBUG(fmt, args...) /* not debugging: do nothing */
#endif

struct aesd_dev
{
    /**
     * TODO: Add structure(s) and locks needed to complete assignment requirements
     */
	struct aesd_circular_buffer buffer;	//last 10 completed entries
	struct aesd_buffer_entry partial;	//write in progress
	struct mutex lock;			//write protection
	struct cdev cdev;     			// Char device structure

     ld_parser_t parser;		//lidar parser

     ld_scan_assembler_t assembler;	//take frames and build full scans
     ld_scan_t scan_scratch;		//~6KB: too big for aesd_frame_cb's stack frame
     wait_queue_head_t scan_waitq;	//readers block here when the queue is empty
     struct lidar_scan scan_queue[LIDAR_SCAN_QUEUE_LEN];
     unsigned int scan_head;		//next slot to write (producer)
     unsigned int scan_tail;		//next slot to read (consumer)
     unsigned int scan_count;		//slots currently filled
     uint32_t scans;			//scans delivered into the queue
     uint32_t scans_dropped;		//scans overwritten before anyone read them
};


#endif // AESD_CHAR_DRIVER_AESDCHAR_H_
