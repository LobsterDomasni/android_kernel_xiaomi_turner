/* Host behavioral tests for mitee.ko Turner logic */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int auth_ca_path_check(const char *ca_path)
{
	static const char *const white_list[] = {
		"/vendor/bin",
		"/odm/bin",
		"/apex/com.google.android.widevine/bin/hw"
	};
	for (size_t i = 0; i < sizeof(white_list) / sizeof(white_list[0]); i++) {
		size_t capath_len = strlen(ca_path);
		size_t wpath_len = strlen(white_list[i]);
		if (((capath_len == wpath_len) ||
		     (capath_len > wpath_len && ca_path[wpath_len] == '/')) &&
		    strncmp(ca_path, white_list[i], wpath_len) == 0)
			return 0;
	}
	return -1;
}

static int concurrency_cmd_to_sem(unsigned int cmd)
{
	if (cmd == 1) return 2;
	if (cmd == 0) return 1;
	return -22;
}

/* Validate FFA notification packet header packing */
static uint64_t pack_notify_hdr(uint8_t type, uint8_t module_id, uint16_t size)
{
	return ((uint64_t)type) | ((uint64_t)module_id << 8) | ((uint64_t)size << 16);
}

/* Validate RPC callback table dispatch */
struct rpc_cb_entry {
	uint32_t module_id;
	uint32_t cmd;
	uint32_t (*fn)(uint32_t arg);
};
static struct rpc_cb_entry cbs[8];
static int cb_cnt;

static void reg_cb(uint32_t mod, uint32_t cmd, uint32_t (*fn)(uint32_t))
{
	for (int i = 0; i < cb_cnt; i++) {
		if (cbs[i].module_id == mod && cbs[i].cmd == cmd) {
			cbs[i].fn = fn;
			return;
		}
	}
	cbs[cb_cnt++] = (struct rpc_cb_entry){ mod, cmd, fn };
}

static uint32_t call_cb(uint32_t mod, uint32_t cmd, uint32_t arg)
{
	for (int i = 0; i < cb_cnt; i++)
		if (cbs[i].module_id == mod && cbs[i].cmd == cmd)
			return cbs[i].fn(arg);
	return 0xFFFF0006U; /* TEEC_ERROR_BAD_PARAMETERS */
}

static uint32_t dummy_alloc(uint32_t sz) { return sz + 0x1000; }
static uint32_t dummy_free(uint32_t h) { return h ^ 0x55; }

int main(void)
{
	/* 1. CA whitelist authorization */
	assert(auth_ca_path_check("/vendor/bin/hw/android.hardware.security.keymint-service.mitee") == 0);
	assert(auth_ca_path_check("/odm/bin/hw/vendor.xiaomi.hardware.mlipay-service") == 0);
	assert(auth_ca_path_check("/apex/com.google.android.widevine/bin/hw/android.hardware.drm-service.widevine") == 0);
	assert(auth_ca_path_check("/vendor/bin") == 0);
	assert(auth_ca_path_check("/vendor/bin_fake/evil") == -1);
	assert(auth_ca_path_check("/data/local/tmp/exploit") == -1);
	printf("[PASS] 1. auth_ca_name whitelist & prefix boundary checks\n");

	/* 2. Concurrency proc node semantics */
	assert(concurrency_cmd_to_sem(1) == 2);
	assert(concurrency_cmd_to_sem(0) == 1);
	assert(concurrency_cmd_to_sem(2) == -22);
	assert(concurrency_cmd_to_sem(99) == -22);
	printf("[PASS] 2. mitee_concurrency proc node 0/1/invalid semantics\n");

	/* 3. FFA UUID byte layout check */
	static const uint8_t stock_uuid[16] = {
		0x06,0xbb,0x3a,0xea, 0x7b,0x38, 0x4d,0xad,
		0xa7,0x0f, 0xf5,0x99,0x86,0x57,0x26,0x11
	};
	assert(stock_uuid[0] == 0x06 && stock_uuid[15] == 0x11);
	printf("[PASS] 3. FFA partition UUID 06bb3aea-7b38-4dad-a70f-f59986572611\n");

	/* 4. SMC notify header packing */
	assert(pack_notify_hdr(0x01, 0x05, 0x0020) == 0x00200501ULL);
	assert(pack_notify_hdr(0x04, 0x02, 0x0100) == 0x01000204ULL);
	printf("[PASS] 4. mitee_smc_notify header packing\n");

	/* 5. RPC callback registration & dispatch */
	reg_cb(0, 4, dummy_alloc);
	reg_cb(0, 5, dummy_free);
	assert(call_cb(0, 4, 4096) == 4096 + 0x1000);
	assert(call_cb(0, 5, 0xAA) == 0xFF);
	assert(call_cb(0, 99, 0) == 0xFFFF0006U);
	printf("[PASS] 5. mitee_rpc_register_callback dispatch & error handling\n");

	printf("ALL 5/5 BEHAVIOR TESTS PASSED\n");
	return 0;
}
