/*
 * gpio_irq_lat.c - threaded GPIO IRQ latency driver, Jetson Nano pin 18.
 * Measures hard-IRQ timestamp to threaded-handler start, in ns.
 */

#include <linux/device.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/kref.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/sort.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#include "gpio_irq_lat.h"

struct gil_priv {
	struct device *dev;
	struct gpio_desc *gpiod;
	int irq;
	struct miscdevice misc;
	struct kref ref;	/* unbind can happen with an open fd */
	bool removed;

	spinlock_t lock;	/* fast lock for hard IRQ fields */
	ktime_t t_hard;
	bool sample_pending;
	u32 gen;
	u32 pending_gen;
	u64 total;
	u64 dropped;

	struct mutex stats_lock; /* mutex for samples and stats */
	u32 stats_gen;
	u64 *samples;
	u32 stored;
	u64 overflow;
	u64 min_ns;
	u64 max_ns;
	u64 sum_ns;
};

struct gil_stats {
	u64 total;
	u64 dropped;
	u64 overflow;
	u64 min_ns;
	u64 median_ns;
	u64 p95_ns;
	u64 max_ns;
	u64 mean_ns;
	u32 stored;
};

struct gil_file {
	struct gil_priv *priv;
	struct mutex buf_lock;
	bool snapshotted;
	char buf[256];
	int len;
};

static void gil_priv_free(struct kref *ref)
{
	struct gil_priv *priv = container_of(ref, struct gil_priv, ref);

	vfree(priv->samples);
	kfree(priv);
}

static int cmp_u64(const void *a, const void *b)
{
	u64 va = *(const u64 *)a;
	u64 vb = *(const u64 *)b;

	if (va < vb)
		return -1;
	if (va > vb)
		return 1;
	return 0;
}

static void gil_reset_stats(struct gil_priv *priv)
{
	unsigned long flags;
	u32 new_gen;

	/* bump gen so an in-flight thread drops pre-reset data */
	spin_lock_irqsave(&priv->lock, flags);
	priv->sample_pending = false;
	priv->gen++;
	new_gen = priv->gen;
	priv->total = 0;
	priv->dropped = 0;
	spin_unlock_irqrestore(&priv->lock, flags);

	mutex_lock(&priv->stats_lock);
	priv->stats_gen = new_gen;
	priv->stored = 0;
	priv->overflow = 0;
	priv->min_ns = 0;
	priv->max_ns = 0;
	priv->sum_ns = 0;
	mutex_unlock(&priv->stats_lock);
}

static int gil_compute_stats(struct gil_priv *priv, struct gil_stats *out)
{
	unsigned long flags;
	u64 *tmp;
	u32 n;
	u64 sum;

	memset(out, 0, sizeof(*out));

	mutex_lock(&priv->stats_lock);
	n = priv->stored;
	if (n == 0) {
		out->overflow = priv->overflow;
		spin_lock_irqsave(&priv->lock, flags);
		out->total = priv->total;
		out->dropped = priv->dropped;
		spin_unlock_irqrestore(&priv->lock, flags);
		mutex_unlock(&priv->stats_lock);
		return 0;
	}
	mutex_unlock(&priv->stats_lock);

	tmp = vmalloc(GIL_CAPACITY * sizeof(u64));
	if (!tmp)
		return -ENOMEM;

	/* always take stats_lock before lock */
	mutex_lock(&priv->stats_lock);
	n = priv->stored;
	out->stored = n;
	out->overflow = priv->overflow;
	out->min_ns = priv->min_ns;
	out->max_ns = priv->max_ns;
	sum = priv->sum_ns;
	if (n > 0)
		memcpy(tmp, priv->samples, n * sizeof(u64));
	spin_lock_irqsave(&priv->lock, flags);
	out->total = priv->total;
	out->dropped = priv->dropped;
	spin_unlock_irqrestore(&priv->lock, flags);
	mutex_unlock(&priv->stats_lock);

	if (n > 0) {
		sort(tmp, n, sizeof(u64), cmp_u64, NULL);
		out->median_ns = tmp[n / 2];
		out->p95_ns = tmp[(n * 95U) / 100U];
		out->mean_ns = div64_u64(sum, n);
	} else {
		out->min_ns = 0;
		out->max_ns = 0;
	}

	vfree(tmp);
	return 0;
}

static bool gil_is_removed(struct gil_priv *priv)
{
	unsigned long flags;
	bool removed;

	spin_lock_irqsave(&priv->lock, flags);
	removed = priv->removed;
	spin_unlock_irqrestore(&priv->lock, flags);

	return removed;
}

static irqreturn_t gil_hard_handler(int irq, void *dev_id)
{
	struct gil_priv *priv = dev_id;
	ktime_t now = ktime_get();
	unsigned long flags;

	spin_lock_irqsave(&priv->lock, flags);
	priv->total++;
	if (priv->sample_pending) {
		/* previous edge not handled yet, keep its timestamp */
		priv->dropped++;
	} else {
		priv->t_hard = now;
		priv->pending_gen = priv->gen;
		priv->sample_pending = true;
	}
	spin_unlock_irqrestore(&priv->lock, flags);

	return IRQ_WAKE_THREAD;
}

static irqreturn_t gil_thread_handler(int irq, void *dev_id)
{
	struct gil_priv *priv = dev_id;
	ktime_t t_thread = ktime_get();
	ktime_t t_hard;
	unsigned long flags;
	u32 gen;
	s64 delta_s;
	u64 delta;

	spin_lock_irqsave(&priv->lock, flags);
	if (!priv->sample_pending) {
		spin_unlock_irqrestore(&priv->lock, flags);
		return IRQ_HANDLED;
	}
	priv->sample_pending = false;
	t_hard = priv->t_hard;
	gen = priv->pending_gen;
	spin_unlock_irqrestore(&priv->lock, flags);

	delta_s = ktime_to_ns(ktime_sub(t_thread, t_hard));
	delta = (delta_s < 0) ? 0 : (u64)delta_s;

	mutex_lock(&priv->stats_lock);
	if (gen != priv->stats_gen) {
		/* reset happened after the hard IRQ ran */
		mutex_unlock(&priv->stats_lock);
		return IRQ_HANDLED;
	}
	if (priv->stored < GIL_CAPACITY) {
		priv->samples[priv->stored] = delta;
		if (priv->stored == 0) {
			priv->min_ns = delta;
			priv->max_ns = delta;
		} else {
			if (delta < priv->min_ns)
				priv->min_ns = delta;
			if (delta > priv->max_ns)
				priv->max_ns = delta;
		}
		priv->sum_ns += delta;
		priv->stored++;
	} else {
		priv->overflow++;
	}
	mutex_unlock(&priv->stats_lock);

	return IRQ_HANDLED;
}

static int gil_open(struct inode *inode, struct file *file)
{
	struct gil_priv *priv = container_of(file->private_data,
					     struct gil_priv, misc);
	struct gil_file *f;
	unsigned long flags;

	f = kzalloc(sizeof(*f), GFP_KERNEL);
	if (!f)
		return -ENOMEM;

	spin_lock_irqsave(&priv->lock, flags);
	if (priv->removed) {
		spin_unlock_irqrestore(&priv->lock, flags);
		kfree(f);
		return -ENODEV;
	}
	kref_get(&priv->ref);
	spin_unlock_irqrestore(&priv->lock, flags);

	mutex_init(&f->buf_lock);
	f->priv = priv;
	file->private_data = f;
	return 0;
}

static int gil_release(struct inode *inode, struct file *file)
{
	struct gil_file *f = file->private_data;

	kref_put(&f->priv->ref, gil_priv_free);
	kfree(f);
	return 0;
}

static ssize_t gil_read(struct file *file, char __user *buf,
			size_t count, loff_t *ppos)
{
	struct gil_file *f = file->private_data;
	struct gil_stats st;
	ssize_t out;
	int ret;

	if (gil_is_removed(f->priv))
		return -ENODEV;

	mutex_lock(&f->buf_lock);
	/* snapshot once even if caller seeks before first read */
	if (*ppos == 0 || !f->snapshotted) {
		ret = gil_compute_stats(f->priv, &st);
		if (ret) {
			mutex_unlock(&f->buf_lock);
			return ret;
		}

		f->len = scnprintf(f->buf, sizeof(f->buf),
			"count=%llu dropped=%llu stored=%u overflow=%llu capacity=%u\n"
			"min_ns=%llu median_ns=%llu p95_ns=%llu max_ns=%llu mean_ns=%llu\n",
			(unsigned long long)st.total,
			(unsigned long long)st.dropped,
			st.stored,
			(unsigned long long)st.overflow,
			GIL_CAPACITY,
			(unsigned long long)st.min_ns,
			(unsigned long long)st.median_ns,
			(unsigned long long)st.p95_ns,
			(unsigned long long)st.max_ns,
			(unsigned long long)st.mean_ns);
		f->snapshotted = true;
	}

	out = simple_read_from_buffer(buf, count, ppos, f->buf, f->len);
	mutex_unlock(&f->buf_lock);
	return out;
}

static long gil_unlocked_ioctl(struct file *file, unsigned int cmd,
			       unsigned long arg)
{
	struct gil_file *f = file->private_data;

	if (cmd != GIL_RESET)
		return -ENOTTY;

	if (gil_is_removed(f->priv))
		return -ENODEV;

	gil_reset_stats(f->priv);
	return 0;
}

static const struct file_operations gil_fops = {
	.owner		= THIS_MODULE,
	.open		= gil_open,
	.release	= gil_release,
	.read		= gil_read,
	.unlocked_ioctl	= gil_unlocked_ioctl,
	.llseek		= default_llseek,
};

static int gil_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct gil_priv *priv;
	int ret;

	priv = kzalloc(sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->samples = vzalloc(GIL_CAPACITY * sizeof(u64));
	if (!priv->samples) {
		kfree(priv);
		return -ENOMEM;
	}

	priv->dev = dev;
	spin_lock_init(&priv->lock);
	mutex_init(&priv->stats_lock);
	kref_init(&priv->ref);

	priv->gpiod = gpiod_get(dev, "irq", GPIOD_IN);
	if (IS_ERR(priv->gpiod)) {
		ret = PTR_ERR(priv->gpiod);
		if (ret != -EPROBE_DEFER)
			dev_err(dev, "gpiod_get(irq) failed: %d\n", ret);
		goto err_free;
	}

	priv->irq = gpiod_to_irq(priv->gpiod);
	if (priv->irq < 0) {
		ret = priv->irq;
		goto err_gpio;
	}

	/* ONESHOT keeps the line masked until the thread returns */
	ret = request_threaded_irq(priv->irq, gil_hard_handler,
				   gil_thread_handler,
				   IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
				   "gpio-irq-lat", priv);
	if (ret)
		goto err_gpio;

	priv->misc.minor = MISC_DYNAMIC_MINOR;
	priv->misc.name = GIL_DEVICE_NAME;
	priv->misc.fops = &gil_fops;

	ret = misc_register(&priv->misc);
	if (ret)
		goto err_irq;

	platform_set_drvdata(pdev, priv);
	dev_info(dev, "probed, irq %d, threaded falling-edge\n", priv->irq);
	return 0;

err_irq:
	free_irq(priv->irq, priv);
err_gpio:
	gpiod_put(priv->gpiod);
err_free:
	vfree(priv->samples);
	kfree(priv);
	return ret;
}

static int gil_remove(struct platform_device *pdev)
{
	struct gil_priv *priv = platform_get_drvdata(pdev);
	unsigned long flags;

	spin_lock_irqsave(&priv->lock, flags);
	priv->removed = true;
	spin_unlock_irqrestore(&priv->lock, flags);

	misc_deregister(&priv->misc);
	free_irq(priv->irq, priv);
	gpiod_put(priv->gpiod);
	dev_info(&pdev->dev, "removed\n");
	kref_put(&priv->ref, gil_priv_free);
	return 0;
}

static const struct of_device_id gil_of_match[] = {
	{ .compatible = "shaurya,gpio-irq-lat" },
	{ }
};
MODULE_DEVICE_TABLE(of, gil_of_match);

static struct platform_driver gil_driver = {
	.probe	= gil_probe,
	.remove	= gil_remove,
	.driver	= {
		.name		= "gpio-irq-lat",
		.of_match_table	= gil_of_match,
	},
};
module_platform_driver(gil_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Shaurya Singh");
MODULE_DESCRIPTION("Jetson Nano threaded GPIO IRQ latency driver");
