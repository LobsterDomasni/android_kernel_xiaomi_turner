/* Host behavioral unit test for mi_thermal_interface logic:
 * verifies board_sensor_trip state machine, hysteresis notifications,
 * trip validation bounds [100..10000], and common sysfs node rw behavior.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int board_temp_value;
static int board_sensor_trip_enable;
static int board_trip_temp_high = -1;
static int board_trip_temp_low = -1;
static int trip_trend = -1;
static int notify_count;
static int last_usb_prop = -1;
static int last_usb_val = -1;

static void mock_sysfs_notify(const char *attr) {
	assert(strcmp(attr, "board_sensor_trip") == 0);
	notify_count++;
}
static void mock_usb_set_property(int prop, int val) {
	last_usb_prop = prop;
	last_usb_val = val;
}

static int trip_store(const char *buf) {
	int enable = 0, temp_low = 0, temp_high = 0;
	if (sscanf(buf, "%d %d %d", &enable, &temp_low, &temp_high) != 3)
		return -22;
	if (enable == 0) {
		if (board_sensor_trip_enable) {
			board_sensor_trip_enable = 0;
			trip_trend = -1;
		}
		return (int)strlen(buf);
	}
	if (enable == 1) {
		int diff = temp_high - temp_low;
		if (diff >= 0 && abs(diff) >= 100 && abs(diff) <= 10000) {
			board_sensor_trip_enable = 1;
			board_trip_temp_low = temp_low;
			board_trip_temp_high = temp_high;
			trip_trend = -1;
			return (int)strlen(buf);
		}
	}
	return (int)strlen(buf);
}

static void board_temp_store(const char *buf) {
	int val = (int)strtol(buf, NULL, 10);
	mock_usb_set_property(37, val);
	board_temp_value = (int)strtol(buf, NULL, 10);
	if (board_sensor_trip_enable) {
		if (board_temp_value < board_trip_temp_low) {
			if (trip_trend == 0)
				mock_sysfs_notify("board_sensor_trip");
			trip_trend = 1;
		} else if (board_temp_value >= board_trip_temp_high) {
			if (trip_trend == 1)
				mock_sysfs_notify("board_sensor_trip");
			trip_trend = 0;
		} else {
			if (trip_trend == -1) {
				mock_sysfs_notify("board_sensor_trip");
				trip_trend = 1;
			}
		}
	}
}

int main(void) {
	/* Invalid param count */
	assert(trip_store("1 35000") == -22);
	/* Hysteresis too small (<100) or too large (>10000) or inverted */
	trip_store("1 35000 35050");
	assert(board_sensor_trip_enable == 0);
	trip_store("1 35000 46000");
	assert(board_sensor_trip_enable == 0);
	trip_store("1 40000 39000");
	assert(board_sensor_trip_enable == 0);
	/* Valid enable: [38000, 40000] */
	trip_store("1 38000 40000");
	assert(board_sensor_trip_enable == 1 && trip_trend == -1);
	/* In-band with trip_trend == -1 -> notifies once, sets trip_trend = 1 */
	board_temp_store("39000");
	assert(last_usb_prop == 37 && last_usb_val == 39000);
	assert(notify_count == 1 && trip_trend == 1);
	/* Crossing >= high while trend==1 -> notifies, sets trend=0 */
	board_temp_store("40000");
	assert(notify_count == 2 && trip_trend == 0);
	/* Staying >= high -> no extra notify */
	board_temp_store("41000");
	assert(notify_count == 2 && trip_trend == 0);
	/* Dropping in-band -> no notify yet */
	board_temp_store("38500");
	assert(notify_count == 2 && trip_trend == 0);
	/* Dropping < low while trend==0 -> notifies, sets trend=1 */
	board_temp_store("37999");
	assert(notify_count == 3 && trip_trend == 1);
	/* Disable resets trend */
	trip_store("0 0 0");
	assert(board_sensor_trip_enable == 0 && trip_trend == -1);
	board_temp_store("45000");
	assert(notify_count == 3);
	printf("mi_thermal_interface host behavior tests PASS\n");
	return 0;
}
