/*
    sensorhub,avg-temp - a moving average over an underlying temperature
    sensor. Packaged as a reusable tree out-of-tree module. 


*/


/* “This driver source file is for devicetree nodes with this compatible. */
#include "zephyr/devicetree.h"
#include <sys/errno.h>
#define DT_DRV_COMPAT   sensorhub_avg_temp


#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(avg_temp, CONFIG_SENSOR_LOG_LEVEL);

#define AVG_TEMP_MAX_WINDOW 16

/* Compile time configuration (const, lives in flash) from device tree */
struct avg_temp_config {
    const struct device *source;    /* the underlying sensor (from the phandle) */
    uint8_t             window;     /* moving average window size */
};

/* Runtime state (mutable, lives in RAM) */
struct avg_temp_data {
    int32_t ring[AVG_TEMP_MAX_WINDOW];
    int8_t  head;
    uint8_t count;
    int32_t avg_temp;
};



static int avg_temp_sample_fetch(const struct device *dev, enum sensor_channel chan) {

    const struct avg_temp_config *cfg = dev->config;
    struct avg_temp_data *data = dev->data;
    struct sensor_value v;
    int rc;

    if (chan != SENSOR_CHAN_ALL && chan != SENSOR_CHAN_DIE_TEMP) {
        return -ENOTSUP;
    }

    /* Read the underlying sensor through the same uniform api */
    rc = sensor_sample_fetch(cfg->source);
    if (rc == 0) {
        rc = sensor_channel_get(cfg->source,SENSOR_CHAN_DIE_TEMP,&v);
    }
    if (rc != 0) {
        return rc;
    }

    /* Push the newest reading into the ring buffer */
    data->ring[data->head] = (int32_t)sensor_value_to_milli(&v);
    data->head = (data->head + 1) % cfg->window;
    if(data->count < cfg->window) {
        data->count++;
    }

    /* Recompute the average over the valid samples */
    int64_t sum = 0;
    for(uint8_t i = 0; i< data->count; i++) {
        sum += data->ring[i];
    }
    data->avg_temp = (int32_t)(sum / data->count);

    return 0;
}



static int avg_temp_channel_get(const struct device *dev, enum sensor_channel chan, struct sensor_value *val) {

    struct avg_temp_data *data = dev->data;

    if(chan != SENSOR_CHAN_DIE_TEMP) {
        return -ENOTSUP;
    }

    val->val1 = data->avg_temp / 1000;
    val->val2 = (data->avg_temp % 1000) * 1000;
    return 0;
}



static const struct sensor_driver_api avg_temp_api = {
    .sample_fetch = avg_temp_sample_fetch,
    .channel_get = avg_temp_channel_get,
};


/* Below init function runs after kernel has started, see below POST_KERNEL and priority */
static int avg_temp_init(const struct device *dev) {

    const struct avg_temp_config *cfg = dev->config;

    if(!device_is_ready(cfg->source)) {
        LOG_ERR("source sensor %s not ready",cfg->source->name);
        return -ENODEV;
    }

    LOG_INF("avg-temp ready (window %u, source %s)", cfg->window, cfg->source->name);
    return 0;

}


#define AVG_TEMP_INIT(inst)                                              \
    BUILD_ASSERT(DT_INST_PROP(inst, window_size) >= 1 &&                 \
                 DT_INST_PROP(inst, window_size) <= AVG_TEMP_MAX_WINDOW, \
                 "window size must be between 1 and 16");                \
                                                                         \
    static struct avg_temp_data avg_temp_data_##inst;                    \
                                                                         \
    static const struct avg_temp_config avg_temp_config_##inst = {       \
        .source = DEVICE_DT_GET(DT_INST_PHANDLE(inst, source)),          \
        .window = DT_INST_PROP(inst, window_size),                       \
    };                                                                   \
                                                                         \
    DEVICE_DT_INST_DEFINE(inst,                                          \
                          avg_temp_init,                                  \
                          NULL,                                           \
                          &avg_temp_data_##inst,                          \
                          &avg_temp_config_##inst,                        \
                          POST_KERNEL,                                    \
                          CONFIG_SENSOR_INIT_PRIORITY,                   \
                          &avg_temp_api);

DT_INST_FOREACH_STATUS_OKAY(AVG_TEMP_INIT)
                            














