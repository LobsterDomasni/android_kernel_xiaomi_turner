#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "boot_fail.h"

struct type_map {
	int warntime;
	int errortimes;
	char name[40];
};

static struct type_map bm_boot_events[] = {
	{15, 25, "early-init"},
	{3,  5,  "late-init"},
	{5,  10, "late-fs"},
	{8,  15, "zygote-start"},
	{5,  10, "Zygote:Preload End"},
	{3,  5,  "SysServerInit_START"},
	{20, 36, "PMS_scan_START"},
	{20, 45, "PMS_READY"},
	{15, 70, "AMS_READY"},
	{5,  10, "boot_completed"},
};

static int map_event_count(int event)
{
	return (event <= 2) ? 1 : (event - 1);
}

static void unwrap_pmsg(uint8_t *dst, const uint8_t *src, int psize, int pstart, int max_cp)
{
	int pmsg_cp_size = max_cp;
	if (psize <= pmsg_cp_size)
		pmsg_cp_size = psize;
	if (pstart >= pmsg_cp_size) {
		memcpy(dst, src, pmsg_cp_size);
	} else {
		const uint8_t *p_buff_end = src + psize;
		memcpy(dst, p_buff_end - (pmsg_cp_size - pstart), pmsg_cp_size - pstart);
		memcpy(dst + (pmsg_cp_size - pstart), src, pstart);
	}
}

int main(void)
{
	/* Verify exact packed binary layouts matching stock Turner blackbox partition */
	assert(sizeof(struct log_table_header) == 48);
	assert(sizeof(struct log_error_type_header) == 188);
	assert(sizeof(struct log_error_header) == 161);
	assert(sizeof(struct log_boot_monitor_header) == 276);
	assert(sizeof(bm_boot_events) == 480);

	/* Verify field offsets in log_table_header */
	struct log_table_header lt = {
		.magic = LOG_TABLE_HEADER_MAGIC,
		.version = BLACKBOX_VERSION,
		.header_size = HEADER_SIZE,
		.boot_index = 0,
		.log_content_offset = LOG_CONTENT_OFFSET,
		.minidump_offset = MINIDUMP_OFFSET,
		.minidump_is_valid = 0,
		.dump_info_offset = DUMP_INFO_OFFSET,
		.control_content_offset = CONTROL_CONTENT_OFFSET,
		.reserve_content_offset = RESERVE_CONTENT_OFFSET,
		.boot_content_offset = BOOT_CONTENT_OFFSET,
	};
	assert((uintptr_t)&lt.control_content_offset - (uintptr_t)&lt == 0x24);
	assert((uintptr_t)&lt.boot_content_offset - (uintptr_t)&lt == 0x2c);
	assert(lt.magic == 0x56775AF41BCDE0F2ULL);
	assert(lt.version == 0x1000);

	/* Verify event_count -> error_init_type_table mapping */
	assert(map_event_count(0) == 1 && error_init_type_table[1] == 901005302);
	assert(map_event_count(2) == 1);
	assert(map_event_count(3) == 2 && error_init_type_table[2] == 901005303);
	assert(map_event_count(9) == 8 && error_init_type_table[8] == 901005309);

	/* Verify pmsg ring buffer unwrap */
	uint8_t ring[10] = {'6','7','8','9','0','1','2','3','4','5'};
	uint8_t out[11] = {0};
	unwrap_pmsg(out, ring, 10, 4, 10);
	assert(memcmp(out, "0123456789", 10) == 0);

	memset(out, 0, sizeof(out));
	unwrap_pmsg(out, ring, 10, 10, 6);
	assert(memcmp(out, "678901", 6) == 0);

	printf("bootmonitor behavior tests: ALL PASSED\n");
	return 0;
}
