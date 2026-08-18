#include "syscalls/device.h"
#include "zephyr/kernel/thread_stack.h"
#include "zephyr/sys/atomic_types.h"
#include "zephyr/toolchain.h"
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>   /* strtol, llabs */
#include <string.h>   /* strcmp */
#include <stdio.h>
#include <sys/errno.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>
#include <zephyr/logging/log.h>


LOG_MODULE_REGISTER(sensorhub, LOG_LEVEL_INF);


#define HOT_LED_INDEX       2   /* LED3 lights up when hot.*/
#define HOT_THRESHOLD_C     30  /* degree Celsius*/
#define SAMPLE_PERIOD_MS    250
#define REPORT_PERIOD_MS    500
#define MSGQ_DEPTH          8
#define ACK_LED_INDEX   0
#define DEBOUNCE_MS     50


/* The message that flows from sample thread to reporter thread (copied into the queue) */
struct temp_sample {
    int64_t             uptime_ms;
    struct sensor_value value;
};

K_MSGQ_DEFINE(temp_msgq, sizeof(struct temp_sample), MSGQ_DEPTH, 4);

/* Lock-free summary of the shell:

Use atomic_t for single-word shared state that may be accessed by multiple threads or ISRs without using a mutex.
*/
#define MILLI_INVALID   INT32_MIN
static atomic_t stat_latest_milli   = ATOMIC_INIT(MILLI_INVALID);
static atomic_t stat_max_milli      = ATOMIC_INIT(MILLI_INVALID);
static atomic_t stat_count          = ATOMIC_INIT(0);   /* processed by reporter */ 
static atomic_t stat_dropped        = ATOMIC_INIT(0);   /* dropped by sampler */
static atomic_t stat_button_presses = ATOMIC_INIT(0);


/* -------- shared serialized resources ---------- */

/* Serialize access to the non-reentrant temperature sensor */
K_MUTEX_DEFINE(sensor_mutex);

K_TIMER_DEFINE(sample_timer,NULL,NULL);


/* Dedicated workqueue, gpio callback will access blocking sensor, 
    so running on it the shared system workqueue is not a good idea 
*/
static K_THREAD_STACK_DEFINE(button_wq_stack, 1024);
static struct k_work_q  button_wq;
static struct k_work    button_work;

/* Node identifiers from the aliases we added in the overlay. Hyphens in an
* alias become underscores in the macro: "status-led" -> status_led. */
/* Resolve the sensor's device object at compile time */
#define TEMP_NODE           DT_NODELABEL(avgtemp)
static const struct device *const temp_dev = DEVICE_DT_GET(TEMP_NODE);


static const struct gpio_dt_spec leds[] = {
    GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led1), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led2), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led3), gpios),
};

#define NUM_LEDS    ARRAY_SIZE(leds)




/* User button gpio specification */
static const struct gpio_dt_spec user_button = GPIO_DT_SPEC_GET(DT_ALIAS(user_button),gpios);
static struct gpio_callback button_cb;


/* Serialized Sensor Read */
static int read_die_temp(struct sensor_value *out) {
    
    int rc;
    k_mutex_lock(&sensor_mutex, K_FOREVER);
    // making the seesor fetch a snapshot
    rc = sensor_sample_fetch(temp_dev);
    if(rc == 0) {
        rc = sensor_channel_get(temp_dev,SENSOR_CHAN_DIE_TEMP,out);
    }
    k_mutex_unlock(&sensor_mutex);
    return rc;

}

/* ---------Sampler Thread --------- */
static void sampler_thread(void *p1, void *p2, void *p3) {

    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    while(1) {


        k_timer_status_sync(&sample_timer);

        struct sensor_value t;

        if( read_die_temp(&t) == 0)  
        {
            struct temp_sample s = { .uptime_ms = k_uptime_get(),  .value = t};

            /* Never block the sampler: drop and count if the queue is full */
            if (k_msgq_put(&temp_msgq, &s, K_NO_WAIT) != 0) {
                atomic_inc(&stat_dropped);
                LOG_WRN("Sample queue full - dropped a reading");
            }
        }

    }

}


/* ----------- Reporter Thread ------------ */
static void reporter_thread(void *p1, void *p2, void *p3) {
    
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    while(1) {

        struct temp_sample s;

        /* Block until a sample is available - no polling , no seperate semaphore */
        k_msgq_get(&temp_msgq, &s, K_FOREVER);

        int32_t milli = (int32_t)sensor_value_to_milli(&s.value);

        if(s.value.val1 >= HOT_THRESHOLD_C) {
            gpio_pin_set_dt(&leds[HOT_LED_INDEX], 1);
        } else {
            gpio_pin_set_dt(&leds[HOT_LED_INDEX], 0);
        }

        atomic_set(&stat_latest_milli, milli);
        if (milli > (int32_t)atomic_get(&stat_max_milli)) {
            atomic_set(&stat_max_milli,milli);  // single write, plain set is safe
        }
        atomic_inc(&stat_count);

        LOG_DBG("temp %d.%03d C", milli / 1000, (int)(llabs(milli) % 1000));


    }

}

/* Two preemptible threads at priority 7, below 
   main's so hardware setup completes before 
   either of them runs  */

K_THREAD_DEFINE(sample_id, 1024, sampler_thread, NULL , NULL, NULL, 7, 0, 0);
K_THREAD_DEFINE(report_id, 1024, reporter_thread, NULL , NULL, NULL, 7, 0, 0);


/* Top Half: ISR context, debounded no blocking */
static void button_pressed_isr(const struct device *port, 
            struct gpio_callback *cb, gpio_port_pins_t pins ) {

    ARG_UNUSED(port);
    ARG_UNUSED(cb);
    ARG_UNUSED(pins);

    static int64_t last_ms; // keeps static count on repeated isrs
    int64_t now = k_uptime_get();
    // if time period less than DEBOUNCE, just return
    if (now - last_ms < DEBOUNCE_MS) {
        return;
    }
    // else we submit it to work-queue and note the updated time
    last_ms = now;
    atomic_inc(&stat_button_presses);
    k_work_submit_to_queue(&button_wq, &button_work);

}


/* Bottom  Half: runs on our own workqueue, may block */
static void button_work_handler(struct k_work *work) {

    ARG_UNUSED(work);
    struct sensor_value t;
    if(read_die_temp(&t) == 0) {
        struct temp_sample s = { .uptime_ms = k_uptime_get(), .value = t};
        (void)k_msgq_put(&temp_msgq, &s, K_NO_WAIT);
    }

    LOG_INF("button: on-demand temperature reading taken");
    gpio_pin_set_dt(&leds[ACK_LED_INDEX], 1);
    k_msleep(500);
    gpio_pin_set_dt(&leds[ACK_LED_INDEX], 0);

}




/* --------------------- shell ------------------------  */
static void print_milli(const struct shell *sh, const char *label, int32_t m ) {

    if (m == MILLI_INVALID) {
        shell_print(sh, "%s: --", label);
    } else {
        shell_print(sh, "%s: %d.%03d C", label, m/1000, (int)(llabs(m) % 1000));
    }

}


/* Sensorhub temperature */
static int cmd_temp(const struct shell *sh, size_t argc, char **argv) {

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    print_milli(sh, "Die temperature", (int32_t)atomic_get(&stat_latest_milli));
    return 0;

}


static int cmd_stats(const struct shell *sh, size_t argc, char **argv) {

    ARG_UNUSED(argc); ARG_UNUSED(argv);

    shell_print(sh, "processed: %u, dropped: %u, queued: %u, button_press: %u",
                (unsigned)atomic_get(&stat_count),
                (unsigned)atomic_get(&stat_dropped),
                k_msgq_num_used_get(&temp_msgq),
            (unsigned)atomic_get(&stat_button_presses));

    print_milli(sh, "latest", (int32_t)atomic_get(&stat_latest_milli));
    print_milli(sh, "Max", (int32_t)atomic_get(&stat_max_milli));
    return 0;
}


/* Adjust the sampler thread frequency */
static int cmd_rate(const struct shell *sh, size_t argc, char **argv) {
 
    ARG_UNUSED(argc);
    char *endptr;
    long ms = strtol(argv[1],&endptr, 10);

    if(*endptr != '\0' || ms < 50 || ms > 60000) {
        // should have sane sampling bounds
        shell_error(sh,"rate must be 50...60000 ms");
        return -EINVAL;
    }
    k_timer_start(&sample_timer, K_MSEC(ms), K_MSEC(ms));
    shell_print(sh,"sample rate set to %ld ms",ms);
    LOG_INF("sample rate changed to %ld ms",ms);
    return 0;
}


/* Sensor hub leds <on|off|toggle> <0-3> --- */
static int cmd_led(const struct shell* sh, size_t argc, char** argv) {

    ARG_UNUSED(argc);

    char *endptr;
    long idx = strtol(argv[2],&endptr,10);
    
    if( *endptr != '\0' || idx < 0 || idx >= (long)NUM_LEDS) {
        shell_error(sh,"index must be 0..%d", (int)NUM_LEDS - 1);
        return -EINVAL;
    }    

    const struct gpio_dt_spec *led = &leds[idx];

    if (strcmp(argv[1],"on") == 0) {
        gpio_pin_set_dt(led, 1);
    } else if(strcmp(argv[1],"off") == 0) {
        gpio_pin_set_dt(led,0);
    } else if (strcmp(argv[1], "toggle") == 0) {
        gpio_pin_toggle_dt(led);
    } else {
        shell_error(sh, "action must be on|off|toggle");
        return -EINVAL;
    }

    shell_print(sh, "LED %ld: %s", idx, argv[1]);
    
    return 0;
}


/* assemble the command tree */
SHELL_STATIC_SUBCMD_SET_CREATE(sub_sensorhub, 
    SHELL_CMD(temp,NULL,"Read the latest on-die temperature.", cmd_temp),
    SHELL_CMD(stats,NULL,"Show sampling statistics.", cmd_stats),
    SHELL_CMD_ARG(led, NULL, "Drive an LED: led <on|off|toggle|blink> <0-3> <blink_count>", cmd_led, 3, 0),
    SHELL_CMD_ARG(rate, NULL, "Set sample period ms: rate <50-60000>", cmd_rate, 2, 0),
    SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(sensorhub, &sub_sensorhub, "Sensor Hub Commands", NULL);


int main(void) {

    if(!device_is_ready(temp_dev)) {
        LOG_WRN("SensorHub: Temperature sensor not ready\n");
    }

    for( size_t i=0; i < NUM_LEDS; i++) {
        if (!gpio_is_ready_dt(&leds[i])) {
            LOG_WRN("SensorHub: LED %u not ready\n", (unsigned int)i);
            return 0;
        }
        gpio_pin_configure_dt(&leds[i], GPIO_OUTPUT_INACTIVE);
    }


    k_work_queue_init(&button_wq);
    k_work_queue_start(&button_wq, button_wq_stack, 
        K_THREAD_STACK_SIZEOF(button_wq_stack), 6, NULL);

    k_work_init(&button_work, button_work_handler);

    gpio_pin_configure_dt(&user_button, GPIO_INPUT);
    gpio_pin_interrupt_configure_dt(&user_button, GPIO_INT_EDGE_TO_ACTIVE);
    gpio_init_callback(&button_cb, button_pressed_isr, BIT(user_button.pin));
    gpio_add_callback_dt(&user_button,&button_cb);


    /* Periodic sampling timer */
    k_timer_start(&sample_timer, K_MSEC(SAMPLE_PERIOD_MS), K_MSEC(SAMPLE_PERIOD_MS));

    LOG_INF("SensorHub Ready. Buffered Logging is Active!.\n");

    return 0;


}