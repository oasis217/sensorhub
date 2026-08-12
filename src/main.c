#include "syscalls/device.h"
#include "zephyr/toolchain.h"
#include <stddef.h>
#include <stdio.h>
#include <sys/errno.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>





/* Node identifiers from the aliases we added in the overlay. Hyphens in an
* alias become underscores in the macro: "status-led" -> status_led. */

/* Resolve the sensor's device object at compile time */
#define TEMP_NODE           DT_NODELABEL(temp)
static const struct device *const temp_dev = DEVICE_DT_GET(TEMP_NODE);


static const struct gpio_dt_spec leds[] = {
    GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led1), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led2), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led3), gpios),
};

#define NUM_LEDS    ARRAY_SIZE(leds)

#define HOT_LED_INDEX       2   /* LED3 lights up when hot.*/
#define HOT_THRESHOLD_C     30  /* degree Celsius*/
#define SAMPLE_PERIOD_MS    1000
#define REPORT_PERIOD_MS    500

/* Shared latest readings, UNSYNCHRONIZED ON PURPOSE */
static struct sensor_value latest_temp;
static bool latest_valid;


K_MUTEX_DEFINE(temp_mutex); /* guards latest temp + latest valid */
K_SEM_DEFINE(sample_ready,0,1); /* producer to consumer signaling new sample value */

/* ---------Sampler Thread --------- */
static void sampler_thread(void *p1, void *p2, void *p3) {

    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    while(1) {

        struct sensor_value t;

        if( (sensor_sample_fetch(temp_dev) == 0) &&
            (sensor_channel_get(temp_dev, SENSOR_CHAN_DIE_TEMP, &t) == 0) ) 
        {
            k_mutex_lock(&temp_mutex, K_FOREVER);
            latest_temp = t;
            latest_valid = true;
            k_mutex_unlock(&temp_mutex);

            k_sem_give(&sample_ready);
        }

        k_msleep(SAMPLE_PERIOD_MS);

    }

}


/* ----------- Reporter Thread ------------ */
static void reporter_thread(void *p1, void *p2, void *p3) {
    
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    while(1) {

        if(latest_valid) {

            k_sem_take(&sample_ready, K_FOREVER);


            struct sensor_value t;
            k_mutex_lock(&temp_mutex, K_FOREVER);
            t = latest_temp;
            k_mutex_unlock(&temp_mutex);
            
            
            bool hot = (t.val1 >= HOT_THRESHOLD_C);
            if(hot) {
                gpio_pin_set_dt(&leds[HOT_LED_INDEX], 1);
            } else {
                gpio_pin_set_dt(&leds[HOT_LED_INDEX], 0);
            }
        }

        k_msleep(REPORT_PERIOD_MS);

    }

}

/* Two preemptible threads at priority 7, below 
   main's so hardware setup completes before 
   either of them runs  */

K_THREAD_DEFINE(sample_id, 1024, sampler_thread, NULL , NULL, NULL, 7, 0, 0);
K_THREAD_DEFINE(report_id, 1024, reporter_thread, NULL , NULL, NULL, 7, 0, 0);



/* Sensorhub temperature */
static int cmd_temp(const struct shell *sh, size_t argc, char **argv) {

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    if(!latest_valid) {
        shell_warn(sh,"no reading yet");
        return 0;
    }

    struct sensor_value t;
    bool valid;

    k_mutex_lock(&temp_mutex,K_FOREVER);
    t = latest_temp;
    valid = latest_valid;
    k_mutex_unlock(&temp_mutex);

    shell_print(sh, "Die temperature: %d.%06d C", t.val1, t.val2);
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
    SHELL_CMD_ARG(led, NULL, "Drive an LED: led <on|off|toggle|blink> <0-3> <blink_count>", cmd_led, 4, 0),
    SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(sensorhub, &sub_sensorhub, "Sensor Hub Commands", NULL);


int main(void) {

    if(!device_is_ready(temp_dev)) {
        printf("SensorHub: Temperature sensor not ready\n");
    }

    for( size_t i=0; i < NUM_LEDS; i++) {
        if (!gpio_is_ready_dt(&leds[i])) {
            printk("SensorHub: LED %u not ready\n", (unsigned int)i);
            return 0;
        }
        gpio_pin_configure_dt(&leds[i], GPIO_OUTPUT_INACTIVE);
    }

    printk("SensorHub Ready, Type 'sensorhub' or press TAB at the prompt.\n");

    return 0;


}