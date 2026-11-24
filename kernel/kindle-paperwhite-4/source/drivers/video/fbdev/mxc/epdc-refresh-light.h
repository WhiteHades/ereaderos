/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef EREADEROS_EPDC_REFRESH_LIGHT_H
#define EREADEROS_EPDC_REFRESH_LIGHT_H

#include <linux/backlight.h>
#include <linux/limits.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>

#define EPDC_LIGHT_DEFAULT_STRIDE 138
#define EPDC_LIGHT_MAX_STEPS 100

/* The consumer owns the class reference until stop returns and users drain. */
struct epdc_refresh_light {
	struct backlight_device *bd;
	struct mutex lock;
	struct delayed_work work;
	int limit;
	int stride;
	int last_error;
	int restore_error;
	unsigned int pending;
	unsigned int steps;
	/* A restore may be owed, even after a failed transport request. */
	bool active;
	bool stopping;
};

static int epdc_light_restore_locked(struct epdc_refresh_light *light)
{
	int ret = 0;

	if (light->active) {
		ret = backlight_device_clear_refresh_limit(light->bd);
		if (!ret) {
			light->active = false;
			light->limit = light->bd->props.max_brightness;
		}
	}
	light->restore_error = ret;
	return ret;
}

static void epdc_light_work(struct work_struct *work)
{
	struct epdc_refresh_light *light =
		container_of(work, struct epdc_refresh_light, work.work);
	int desired, next, ret;

	mutex_lock(&light->lock);
	if (light->stopping || light->pending || !light->active)
		goto out;
	desired = backlight_device_get_requested_brightness(light->bd);
	if (desired < 0) {
		light->last_error = desired;
		epdc_light_restore_locked(light);
		goto out;
	}
	if (desired <= light->limit || light->steps >= EPDC_LIGHT_MAX_STEPS) {
		ret = epdc_light_restore_locked(light);
		if (ret)
			light->last_error = ret;
		goto out;
	}
	next = light->limit + min(light->stride,
				 light->bd->props.max_brightness - light->limit);
	light->limit = next;
	ret = backlight_device_set_refresh_limit(light->bd, next);
	light->steps++;
	if (ret) {
		light->last_error = ret;
		epdc_light_restore_locked(light);
		goto out;
	}
	mod_delayed_work(system_wq, &light->work, msecs_to_jiffies(1));
out:
	mutex_unlock(&light->lock);
}

static void epdc_refresh_light_init(struct epdc_refresh_light *light,
				    struct backlight_device *bd)
{
	*light = (struct epdc_refresh_light) {
		.bd = bd,
		.limit = bd->props.max_brightness,
		.stride = EPDC_LIGHT_DEFAULT_STRIDE,
	};
	mutex_init(&light->lock);
	INIT_DELAYED_WORK(&light->work, epdc_light_work);
}

static int epdc_refresh_light_begin(struct epdc_refresh_light *light,
				     int start, int stride)
{
	int desired, limit, ret;
	int old_limit, old_stride;
	unsigned int old_steps;
	bool preserve_hold;

	mutex_lock(&light->lock);
	if (light->stopping) {
		ret = -ENXIO;
		goto out;
	}
	if (start < 0 || start > light->bd->props.max_brightness ||
	    stride < 0 || stride > light->bd->props.max_brightness) {
		ret = -EINVAL;
		goto out;
	}
	if (light->pending == UINT_MAX) {
		ret = -EOVERFLOW;
		goto out;
	}
	desired = backlight_device_get_requested_brightness(light->bd);
	if (desired <= 0) {
		ret = desired;
		goto out;
	}
	cancel_delayed_work(&light->work);
	old_limit = light->limit;
	old_stride = light->stride;
	old_steps = light->steps;
	preserve_hold = light->pending && light->active;
	limit = light->pending ? min(light->limit, start) : start;
	light->active = true;
	light->limit = limit;
	light->stride = stride ? stride : EPDC_LIGHT_DEFAULT_STRIDE;
	light->steps = 0;
	ret = backlight_device_set_refresh_limit(light->bd, limit);
	if (ret) {
		light->last_error = ret;
		if (preserve_hold) {
			light->limit = old_limit;
			light->stride = old_stride;
			light->steps = old_steps;
			light->restore_error = backlight_device_set_refresh_limit(
				light->bd, old_limit);
		} else {
			epdc_light_restore_locked(light);
		}
		goto out;
	}
	light->last_error = 0;
	light->restore_error = 0;
	light->pending++;
	ret = 1;
out:
	mutex_unlock(&light->lock);
	return ret;
}

static int epdc_refresh_light_finish(struct epdc_refresh_light *light, bool ramp)
{
	int ret = 0;

	mutex_lock(&light->lock);
	if (light->stopping) {
		ret = -ENXIO;
		goto out;
	}
	if (!light->pending) {
		ret = -EINVAL;
		goto out;
	}
	light->pending--;
	if (!light->pending && light->active) {
		if (ramp)
			mod_delayed_work(system_wq, &light->work, msecs_to_jiffies(10));
		else {
			ret = epdc_light_restore_locked(light);
			if (ret)
				light->last_error = ret;
		}
	}
out:
	mutex_unlock(&light->lock);
	return ret;
}

static int epdc_refresh_light_restore(struct epdc_refresh_light *light)
{
	int ret;

	mutex_lock(&light->lock);
	cancel_delayed_work(&light->work);
	ret = epdc_light_restore_locked(light);
	if (ret)
		light->last_error = ret;
	mutex_unlock(&light->lock);
	return ret;
}

static int epdc_refresh_light_stop(struct epdc_refresh_light *light)
{
	int ret;

	mutex_lock(&light->lock);
	light->stopping = true;
	mutex_unlock(&light->lock);
	cancel_delayed_work_sync(&light->work);
	mutex_lock(&light->lock);
	light->pending = 0;
	ret = epdc_light_restore_locked(light);
	if (ret)
		light->last_error = ret;
	mutex_unlock(&light->lock);
	return ret;
}

#endif
