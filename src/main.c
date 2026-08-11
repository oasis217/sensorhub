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
static const struct gpio_dt_spec leds[] = {
    GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led1), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led2), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led3), gpios),
};

#define NUM_LEDS    ARRAY_SIZE(leds)

/* Resolve the sensor's device object at compile time */
#define TEMP_NODE           DT_NODELABEL(temp)
static const struct device *const temp_dev = DEVICE_DT_GET(TEMP_NODE);

/* Sensorhub temperature */
static int cmd_temp(const struct shell *sh, size_t argc, char **argv) {

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    struct sensor_value temp_val;
    int ret = sensor_sample_fetch(temp_dev);

    if(ret == 0) {
        ret = sensor_channel_get(temp_dev, SENSOR_CHAN_DIE_TEMP, &temp_val);
    }
    if(ret != 0) {
        shell_error(sh, "temperature read failed (%d)\n", ret);
        return ret;
    }

    shell_print(sh, "Die temperature: %d.%06d C", temp_val.val1, temp_val.val2);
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
    } else if (strcmp(argv[1], "blink") == 0) {

        // First get the num of counts
        long blink_count = strtol(argv[3],&endptr,10);
        if (*endptr != '\0' || blink_count < 0) {
           shell_error(sh,"blink count must be a valid integer greater than 0\n");
           return -EINVAL; 
        }

        for(size_t i=0; i<blink_count; i++) {
            gpio_pin_toggle_dt(led);
            k_msleep(100);
        }

    } else {
        shell_error(sh, "action must be on|off|toggle|blink");
        return -EINVAL;
    }

    shell_print(sh, "LED %ld: %s", idx, argv[1]);
    
    return 0;
}


/* assemble the command tree */
SHELL_STATIC_SUBCMD_SET_CREATE(sub_sensorhub, 
    SHELL_CMD(temp,NULL,"Read the on-die temperature.", cmd_temp),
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