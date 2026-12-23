// SPDX-License-Identifier: GPL-2.0
// Based on Lab 5.3 simplebuf.c. Each minor now owns a FIFO stream.
#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#define DEVICE_NAME "sbpipe"
#define DEVICE_COUNT 2
#define ATOMIC_BYTES 64

static unsigned int capacity = 4096;
module_param(capacity, uint, 0444);
MODULE_PARM_DESC(capacity, "Bytes per device (minimum 64)");

struct sbpipe_device {
	struct cdev cdev;
	dev_t devt;
	struct mutex lock;
	wait_queue_head_t readers, writers;
	u8 *buffer, *scratch;
	size_t head, tail, count;
	unsigned int open_writers;
};

static dev_t first_devt;
static struct sbpipe_device sbdevs[DEVICE_COUNT];
static struct class *sbclass;

static int sbpipe_open(struct inode *inode, struct file *filp)
{
	struct sbpipe_device *dev = container_of(inode->i_cdev,
						struct sbpipe_device, cdev);
	int ret = stream_open(inode, filp);

	if (ret)
		return ret;
	filp->private_data = dev;
	if (filp->f_mode & FMODE_WRITE) {
		mutex_lock(&dev->lock);
		WRITE_ONCE(dev->open_writers, dev->open_writers + 1);
		mutex_unlock(&dev->lock);
	}
	return 0;
}

static int sbpipe_release(struct inode *inode, struct file *filp)
{
	struct sbpipe_device *dev = filp->private_data;
	bool last;

	if (filp->f_mode & FMODE_WRITE) {
		mutex_lock(&dev->lock);
		WRITE_ONCE(dev->open_writers, dev->open_writers - 1);
		last = !dev->open_writers;
		mutex_unlock(&dev->lock);
		if (last)
			wake_up_interruptible(&dev->readers);
	}
	return 0;
}

static ssize_t sbpipe_read(struct file *filp, char __user *buf,
			   size_t len, loff_t *ppos)
{
	struct sbpipe_device *dev = filp->private_data;
	size_t n, first;

	if (!len)
		return 0;
	for (;;) {
		if (mutex_lock_interruptible(&dev->lock))
			return -ERESTARTSYS;
		if (dev->count)
			break;
		if (!dev->open_writers) {
			mutex_unlock(&dev->lock);
			return 0;
		}
		mutex_unlock(&dev->lock);
		if (filp->f_flags & O_NONBLOCK)
			return -EAGAIN;
		/* Lockless hints only. Another reader may win the next lock. */
		if (wait_event_interruptible(dev->readers,
					     READ_ONCE(dev->count) ||
					     !READ_ONCE(dev->open_writers)))
			return -ERESTARTSYS;
	}

	n = min(len, dev->count);
	first = min_t(size_t, n, capacity - dev->head);
	if (copy_to_user(buf, dev->buffer + dev->head, first) ||
	    (n > first && copy_to_user(buf + first, dev->buffer, n - first))) {
		mutex_unlock(&dev->lock);
		return -EFAULT;
	}
	/* Commit only after both parts reached userspace. */
	dev->head = (dev->head + n) % capacity;
	WRITE_ONCE(dev->count, dev->count - n);
	mutex_unlock(&dev->lock);
	wake_up_interruptible(&dev->writers);
	return n;
}

static ssize_t sbpipe_write(struct file *filp, const char __user *buf,
			    size_t len, loff_t *ppos)
{
	struct sbpipe_device *dev = filp->private_data;
	size_t need = len <= ATOMIC_BYTES ? len : 1;
	size_t n, first;

	if (!len)
		return 0;
	for (;;) {
		if (mutex_lock_interruptible(&dev->lock))
			return -ERESTARTSYS;
		if (capacity - dev->count >= need)
			break;
		mutex_unlock(&dev->lock);
		if (filp->f_flags & O_NONBLOCK)
			return -EAGAIN;
		if (wait_event_interruptible(dev->writers,
					     capacity - READ_ONCE(dev->count) >= need))
			return -ERESTARTSYS;
	}

	n = min_t(size_t, len, capacity - dev->count);
	if (copy_from_user(dev->scratch, buf, n)) {
		mutex_unlock(&dev->lock);
		return -EFAULT;
	}
#ifdef SBPIPE_MUTATION
	/* Negative control: lose ownership of scratch before committing it.
	 * Keep ring bounds protected even in this deliberately broken build.
	 */
	if (n == ATOMIC_BYTES) {
		mutex_unlock(&dev->lock);
		msleep(100);
		mutex_lock(&dev->lock);
		if (capacity - dev->count < n) {
			mutex_unlock(&dev->lock);
			return -EAGAIN;
		}
	}
#endif
	first = min_t(size_t, n, capacity - dev->tail);
	memcpy(dev->buffer + dev->tail, dev->scratch, first);
	memcpy(dev->buffer, dev->scratch + first, n - first);
	dev->tail = (dev->tail + n) % capacity;
	WRITE_ONCE(dev->count, dev->count + n);
	mutex_unlock(&dev->lock);
	wake_up_interruptible(&dev->readers);
	return n;
}

static __poll_t sbpipe_poll(struct file *filp, poll_table *wait)
{
	struct sbpipe_device *dev = filp->private_data;
	__poll_t mask = 0;

	poll_wait(filp, &dev->readers, wait);
	poll_wait(filp, &dev->writers, wait);
	mutex_lock(&dev->lock);
	if (dev->count)
		mask |= EPOLLIN | EPOLLRDNORM;
	if (dev->count < capacity)
		mask |= EPOLLOUT | EPOLLWRNORM;
	mutex_unlock(&dev->lock);
	return mask;
}

static const struct file_operations sbpipe_fops = {
	.owner = THIS_MODULE,
	.open = sbpipe_open,
	.release = sbpipe_release,
	.read = sbpipe_read,
	.write = sbpipe_write,
	.poll = sbpipe_poll,
};

static void sbpipe_unregister_device(struct sbpipe_device *dev)
{
	device_destroy(sbclass, dev->devt);
	cdev_del(&dev->cdev);
	kvfree(dev->scratch);
	kvfree(dev->buffer);
}

static int sbpipe_register_device(unsigned int i)
{
	struct sbpipe_device *dev = &sbdevs[i];
	struct device *node;
	int ret = -ENOMEM;

	dev->devt = first_devt + i;
	mutex_init(&dev->lock);
	init_waitqueue_head(&dev->readers);
	init_waitqueue_head(&dev->writers);
	dev->buffer = kvmalloc(capacity, GFP_KERNEL);
	if (!dev->buffer)
		return -ENOMEM;
	dev->scratch = kvmalloc(capacity, GFP_KERNEL);
	if (!dev->scratch)
		goto err_buffer;

	cdev_init(&dev->cdev, &sbpipe_fops);
	dev->cdev.owner = THIS_MODULE;
	ret = cdev_add(&dev->cdev, dev->devt, 1);
	if (ret)
		goto err_scratch;
	node = device_create(sbclass, NULL, dev->devt, NULL, "sbpipe%u", i);
	if (IS_ERR(node)) {
		ret = PTR_ERR(node);
		cdev_del(&dev->cdev);
		goto err_scratch;
	}
	pr_info("sbpipe: /dev/sbpipe%u major=%u minor=%u capacity=%u\n",
		i, MAJOR(dev->devt), MINOR(dev->devt), capacity);
	return 0;

err_scratch:
	kvfree(dev->scratch);
err_buffer:
	kvfree(dev->buffer);
	return ret;
}

static int __init sbpipe_init(void)
{
	unsigned int i;
	int ret;

	if (capacity < ATOMIC_BYTES)
		return -EINVAL;
	ret = alloc_chrdev_region(&first_devt, 0, DEVICE_COUNT, DEVICE_NAME);
	if (ret)
		return ret;
	sbclass = class_create(DEVICE_NAME);
	if (IS_ERR(sbclass)) {
		ret = PTR_ERR(sbclass);
		goto err_region;
	}
#ifdef SBPIPE_MUTATION
	pr_info("sbpipe: MUTATION scratch lock dropped before commit\n");
#endif
	for (i = 0; i < DEVICE_COUNT; ++i) {
		ret = sbpipe_register_device(i);
		if (ret)
			goto err_devices;
	}
	return 0;

err_devices:
	while (i)
		sbpipe_unregister_device(&sbdevs[--i]);
	class_destroy(sbclass);
err_region:
	unregister_chrdev_region(first_devt, DEVICE_COUNT);
	return ret;
}

static void __exit sbpipe_exit(void)
{
	unsigned int i = DEVICE_COUNT;

	while (i)
		sbpipe_unregister_device(&sbdevs[--i]);
	class_destroy(sbclass);
	unregister_chrdev_region(first_devt, DEVICE_COUNT);
	pr_info("sbpipe: unregistered\n");
}

module_init(sbpipe_init);
module_exit(sbpipe_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Two independent FIFO streams with atomic writes up to 64 bytes");
