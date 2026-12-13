/**
 * @file aesdchar.c
 * @brief Functions and data related to the AESD char driver implementation
 *
 * Based on the implementation of the "scull" device driver, found in
 * Linux Device Drivers example code.
 *
 * @author Dan Walkes
 * @date 2019-10-22
 * @copyright Copyright (c) 2019
 *
 */

#include <linux/module.h>
#include <linux/init.h>
#include <linux/printk.h>
#include <linux/types.h>
#include <linux/cdev.h>
#include <linux/fs.h> // file_operations
#include "aesdchar.h"
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/string.h>
#include <linux/overflow.h>
#include <linux/err.h>


int aesd_major =   0; // use dynamic major
int aesd_minor =   0;

MODULE_AUTHOR("Vladimir Dimov");
MODULE_LICENSE("Dual BSD/GPL");
MODULE_DESCRIPTION("AESD character device driver with circular buffer");

struct aesd_dev aesd_device;

static int aesd_open(struct inode *inode, struct file *filp)
{
    struct aesd_dev *dev;

    PDEBUG("open\n");

    dev = container_of(inode->i_cdev,
                       struct aesd_dev,
                       cdev);

    filp->private_data = dev;

    return 0;
}

static int aesd_release(struct inode *inode, struct file *filp)
{
    PDEBUG("release\n");

    filp->private_data = NULL;

    return 0;
}

static ssize_t aesd_read(struct file *filp,
                         char __user *buf,
                         size_t count,
                         loff_t *f_pos)
{
    struct aesd_dev *dev = filp->private_data;
    struct aesd_buffer_entry *entry;
    size_t entry_offset;
    size_t bytes_to_copy;
    size_t not_copied;
    size_t copied;
    size_t total = 0;
    ssize_t retval;

    if (*f_pos < 0)
        return -EINVAL;

    if (count == 0)
        return 0;

    if (mutex_lock_interruptible(&dev->lock))
        return -ERESTARTSYS;

    while (total < count) {

        if ((u64)*f_pos > SIZE_MAX)
            break;

        entry = aesd_circular_buffer_find_entry_offset_for_fpos(
            &dev->buffer,
            (size_t)*f_pos,
            &entry_offset);

        /* End of available data. */
        if (!entry)
            break;

        bytes_to_copy = min(count - total,
                            entry->size - entry_offset);

        not_copied = copy_to_user(
            buf + total,
            entry->buffptr + entry_offset,
            bytes_to_copy);

        copied = bytes_to_copy - not_copied;

        *f_pos += copied;
        total += copied;

        if (not_copied) {
            retval = total ? (ssize_t)total : -EFAULT;
            goto unlock;
        }
    }

    retval = total;

unlock:
    mutex_unlock(&dev->lock);

    return retval;
}

static ssize_t aesd_write(struct file *filp,
                          const char __user *buf,
                          size_t count,
                          loff_t *f_pos)
{
    struct aesd_dev *dev = filp->private_data;
    char *input;
    char *new_buffer;
    const char *newline;
    size_t processed = 0;
    size_t chunk_size;
    size_t new_size;
    ssize_t retval;

    if (count == 0)
        return 0;

    /* Protect the entire write operation. */
    if (mutex_lock_interruptible(&dev->lock))
        return -ERESTARTSYS;

    /* Copy incoming data from user space. */
    input = memdup_user(buf, count);

    if (IS_ERR(input)) {
        retval = PTR_ERR(input);
        goto unlock;
    }

    while (processed < count) {

        /* Find the next command terminator. */
        newline = memchr(input + processed,
                         '\n',
                         count - processed);

        chunk_size = newline
            ? newline - (input + processed) + 1
            : count - processed;

        /* Prevent integer overflow. */
        if (check_add_overflow(dev->pending_write.size,
                               chunk_size, &new_size)) {
            retval = -EOVERFLOW;
            goto free_input;
        }

        /* Extend the pending command. */
        new_buffer = krealloc(dev->pending_write.buffptr,
                              new_size,
                              GFP_KERNEL);

        if (!new_buffer) {
            retval = -ENOMEM;
            goto free_input;
        }

        memcpy(new_buffer + dev->pending_write.size,
               input + processed,
               chunk_size);

        dev->pending_write.buffptr = new_buffer;
        dev->pending_write.size = new_size;

        processed += chunk_size;

        if (newline) {

            /* Release the oldest command if full. */
            if (dev->buffer.full) {
                kfree(dev->buffer.entry[
                    dev->buffer.in_offs].buffptr);
            }

            /* Transfer ownership to the circular buffer. */
            aesd_circular_buffer_add_entry(
                &dev->buffer,
                &dev->pending_write);

            /* Prepare for the next command. */
            dev->pending_write.buffptr = NULL;
            dev->pending_write.size = 0;
        }
    }

    retval = processed;

free_input:
    kfree(input);

    /* Report bytes already accepted on partial success. */
    if (processed)
        retval = processed;

unlock:
    mutex_unlock(&dev->lock);

    return retval;
}

struct file_operations aesd_fops = {
    .owner =    THIS_MODULE,
    .read =     aesd_read,
    .write =    aesd_write,
    .open =     aesd_open,
    .release =  aesd_release,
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
            "aesdchar");
    aesd_major = MAJOR(dev);
    if (result < 0) {
        printk(KERN_WARNING "Can't get major %d\n", aesd_major);
        return result;
    }
    memset(&aesd_device,0,sizeof(struct aesd_dev));

    aesd_circular_buffer_init(&aesd_device.buffer);

    mutex_init(&aesd_device.lock);

    aesd_device.pending_write.buffptr = NULL;
    aesd_device.pending_write.size = 0;

    result = aesd_setup_cdev(&aesd_device);

    if( result ) {
        mutex_destroy(&aesd_device.lock);
        unregister_chrdev_region(dev, 1);
    }
    return result;

}

static void aesd_cleanup_module(void)
{
    dev_t devno = MKDEV(aesd_major, aesd_minor);
    unsigned int index;

    cdev_del(&aesd_device.cdev);

    /* Release all completed commands. */
    for (index = 0;
         index < AESDCHAR_MAX_WRITE_OPERATIONS_SUPPORTED;
         index++) {

        kfree(aesd_device.buffer.entry[index].buffptr);
    }

    /* Release any incomplete command. */
    kfree(aesd_device.pending_write.buffptr);

    mutex_destroy(&aesd_device.lock);

    unregister_chrdev_region(devno, 1);
}



module_init(aesd_init_module);
module_exit(aesd_cleanup_module);
