#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define simple_strtol strtol
#include "nt36536e_touch_turner/mp_csv.h"
int main(void)
{
	const char *csv = "X_Channel:,2\r\nAIN_X:\r\n0,255,\r\nGrid:\r\n-12,5\r\n6,-10,\r\nY_Channel:,2\n";
	int32_t v = 0, arr[4] = {0};
	uint8_t ain[2] = {0};
	assert(!mp_scalar(csv, "X_Channel:", &v) && v == 2);
	assert(!mp_matrix(csv, "AIN_X:", ain, 2, 1, 2, true, true) && ain[1] == 255);
	assert(!mp_matrix(csv, "Grid:", arr, 2, 2, 4, false, false) && !arr[0]);
	assert(!mp_matrix(csv, "Grid:", arr, 2, 2, 4, false, true));
	assert(arr[0] == -12 && arr[1] == 5 && arr[2] == 6 && arr[3] == -10);
	assert(!mp_scalar(csv, "Y_Channel:", &v) && v == 2);
	assert(mp_scalar(csv, "Channel:", &v));
	assert(mp_matrix(csv, "Grid:", arr, 2, 3, 4, false, true));
	assert(mp_matrix("A:\n1", "A:", arr, 2, 1, 4, false, true));
	assert(mp_matrix("A:\n1,256", "A:", ain, 2, 1, 2, true, true));
	assert(mp_matrix("A:\n-1,0", "A:", ain, 2, 1, 2, true, true));
	assert(mp_matrix("A:\n1,,0", "A:", arr, 2, 1, 4, false, true));
	assert(mp_matrix("A:\n1,2,3", "A:", arr, 2, 1, 4, false, true));
	assert(mp_number("2147483648", &v) && mp_number("-2147483649", &v));
	assert(!mp_number("-2147483648", &v) && v == INT32_MIN);
	assert(!mp_number(" +2147483647 ", &v) && v == INT32_MAX);
	char long_row[540] = "A:\n";
	memset(long_row + 3, '1', 536);
	assert(mp_matrix(long_row, "A:", arr, 1, 1, 4, false, false));
	assert(!mp_number("00000000001", &v) && v == 1);
	assert(mp_scalar("X_Channel:,2,99", "X_Channel:", &v));
	assert(mp_matrix("A:extra:\n1,2", "A:", arr, 2, 1, 4, false, false));
	assert(!mp_matrix("A:\n1,2, ", "A:", arr, 2, 1, 4, false, false));
	puts("MP CSV tests PASS");
}
