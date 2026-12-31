#ifndef __BOOTTIME_H__
#define __BOOTTIME_H__

#include <linux/types.h>

#define BOOT_STR_SIZE 256
#define BUF_COUNT 12
#define LOGS_PER_BUF 80
#define MSG_SIZE 128

struct log_t {
	char *comm_event;
	pid_t pid;
	u64 timestamp;
};

#endif
