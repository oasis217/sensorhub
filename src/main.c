#include "syscalls/device.h"
#include <stdio.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/sensor.h>


/* Node identifiers from the aliases we added in the overlay. Hyphens in an
* alias become underscores in the macro: "status-led" -> status_led. */
#define STATUS_LED_NODE     DT_ALIAS(status_led)
#define USER_BUTTON_NODE    DT_ALIAS(user_button)
#define HEARTBEAT_LED_NODE  DT_ALIAS(heartbeat_led)

#define TEMP_NODE           DT_NODELABEL(temp)




/* Build the GPIO specs at compile time from the devicetree. */
static const struct gpio_dt_spec status_led = GPIO_DT_SPEC_GET(STATUS_LED_NODE, gpios);
static const struct gpio_dt_spec user_button = GPIO_DT_SPEC_GET(USER_BUTTON_NODE, gpios);
static const struct gpio_dt_spec heartbeat_led = GPIO_DT_SPEC_GET(HEARTBEAT_LED_NODE, gpios);


/* Resolve the sensor's device object at compile time */
static const struct device *const temp_dev = DEVICE_DT_GET(TEMP_NODE);



#define POLL_INTERVAL_MS    100
#define SLEEP_TIME_MS       1000
#define SAMPLE_INTERVAL_MS  1000

int main(void) {

    /* Are the underlying gpio controllers initialized and usable */
    if(!gpio_is_ready_dt(&status_led) || !(gpio_is_ready_dt(&user_button)) 
        || !(gpio_is_ready_dt(&heartbeat_led))) {
        printf("SensorHub: GPIO device not ready\n");
        return 0;
    }


    if(!device_is_ready(temp_dev)) {
        printf("SensorHub: Temperature sensor not ready\n");
    }



    /* LED as output, initially OFF (logical inactive). Active-low polarity
* comes from dt_flags automatically, so "inactive" really is "off". */
    if (gpio_pin_configure_dt(&status_led,GPIO_OUTPUT_ACTIVE) < 0) {
        printf("SensorHub: failed to configure led\n");
        return 0;
    }

    if (gpio_pin_configure_dt(&user_button, GPIO_INPUT) < 0) {
        printf("SensorHub: Failed to configure user_button\n");
        return 0;
    }

    if (gpio_pin_configure_dt(&heartbeat_led, GPIO_OUTPUT_ACTIVE) < 0) {
        printf("SensorHub: failed to configure heartbeat led\n");
    }

    printf("SensorHub: Hold Button-1 to switch-on LED 1\n");
    printf("SensorHub: Sampling Die Temperature\n");

    while(1) {


        struct sensor_value temp;
        int ret;

        /* Take fresh reading from the hardware */
        ret = sensor_sample_fetch(temp_dev);
        if(ret != 0) {
            printf("SensorHub: sample fetch failed (%d)\n", ret);
            k_msleep(SAMPLE_INTERVAL_MS);
            continue;
        }

        /* Get the value out of the snapshot taken in previous step */
        ret = sensor_channel_get(temp_dev, SENSOR_CHAN_DIE_TEMP, &temp);
        if (ret != 0) {
            printf("SensorHub: channel_get failed (%d)\n", ret);
            continue;
        }

        /* Print the fixed-point value directly: val1 = whole degrees,
        * val2 = millionths. %06d zero-pads the fraction to six digits.
        * Die temperature is always positive, so sign handling is trivial */
        printf("Die Temperature: %d.%06d\n", temp.val1, temp.val2);


        /* Logical read: 1 == pressed, despite the button being active-low.
        * The dt_flags make gpio_pin_get_dt() do the inversion */

        gpio_pin_toggle_dt(&heartbeat_led);

        int pressed = gpio_pin_get_dt(&user_button);

        if (pressed < 0) {
            printf("SensorHub: Button read error %d\n", pressed);
        } else {
            gpio_pin_set_dt(&status_led, pressed);
        }

        k_msleep(POLL_INTERVAL_MS);
    }

    return 0;


}