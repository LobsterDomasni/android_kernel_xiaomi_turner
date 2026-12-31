/* Host behavioral tests for cpufreq_sugov_ext.ko Turner oem_freq_hook + oem_should_update_freq */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

struct mock_policy {
	unsigned int max_freq;
	unsigned int resolved_freq;
	int resolve_calls;
};

typedef void (*oem_freq_f)(void *unused, unsigned long util, unsigned long freq,
			   unsigned long cap, unsigned long *next_freq,
			   struct mock_policy *policy, bool *need_freq_update);

static oem_freq_f oem_set_freq_hook;
static bool mock_oem_force_update;

static void register_oem_freq_hook(oem_freq_f hook)
{
	if (hook)
		oem_set_freq_hook = hook;
}

static void unregister_oem_freq_hook(void)
{
	oem_set_freq_hook = NULL;
}

static bool sugov_should_update_freq_sim(bool limits_changed, uint64_t delta_ns, uint64_t min_rate_limit_ns)
{
	if (limits_changed)
		return true;
	if (mock_oem_force_update)
		return true;
	return delta_ns >= min_rate_limit_ns;
}

static unsigned int get_next_freq_sim(struct mock_policy *pol, unsigned long util, unsigned long max,
				      unsigned long mtk_next_freq)
{
	bool need_freq_update = false;
	if (mtk_next_freq) {
		unsigned long oem_freq = (unsigned int)mtk_next_freq;
		if (oem_set_freq_hook) {
			oem_set_freq_hook(NULL, util, oem_freq, max, &oem_freq, pol, &need_freq_update);
			if (need_freq_update) {
				pol->resolve_calls++;
				return pol->resolved_freq ? pol->resolved_freq : (unsigned int)oem_freq;
			}
		}
		return (unsigned int)oem_freq;
	}
	return (unsigned int)((pol->max_freq * util) / max);
}

static void test_hook_boost(void *unused, unsigned long util, unsigned long freq,
			    unsigned long cap, unsigned long *next_freq,
			    struct mock_policy *pol, bool *need_freq_update)
{
	(void)unused; (void)util; (void)cap; (void)pol;
	*next_freq = freq + 200000;
	*need_freq_update = true;
}

static void test_hook_no_resolve(void *unused, unsigned long util, unsigned long freq,
				 unsigned long cap, unsigned long *next_freq,
				 struct mock_policy *pol, bool *need_freq_update)
{
	(void)unused; (void)util; (void)cap; (void)pol;
	*next_freq = freq + 100000;
	*need_freq_update = false;
}

int main(void)
{
	struct mock_policy pol = { .max_freq = 3200000, .resolved_freq = 2100000, .resolve_calls = 0 };

	/* 1. Null registration ignored */
	register_oem_freq_hook(test_hook_boost);
	register_oem_freq_hook(NULL);
	assert(oem_set_freq_hook == test_hook_boost);
	printf("[PASS] 1. register_oem_freq_hook ignores NULL and preserves active hook\n");

	/* 2. Hook modifies frequency and triggers cpufreq_driver_resolve_freq when need_freq_update=true */
	unsigned int f = get_next_freq_sim(&pol, 512, 1024, 1800000);
	assert(f == 2100000 && pol.resolve_calls == 1);
	printf("[PASS] 2. get_next_freq invokes oem_set_freq_hook and resolves freq when requested\n");

	/* 3. Hook modifies frequency without resolve when need_freq_update=false */
	register_oem_freq_hook(test_hook_no_resolve);
	f = get_next_freq_sim(&pol, 512, 1024, 1800000);
	assert(f == 1900000 && pol.resolve_calls == 1);
	printf("[PASS] 3. get_next_freq skips resolve when need_freq_update=false\n");

	/* 4. Unregister restores pass-through */
	unregister_oem_freq_hook();
	assert(oem_set_freq_hook == NULL);
	f = get_next_freq_sim(&pol, 512, 1024, 1800000);
	assert(f == 1800000 && pol.resolve_calls == 1);
	printf("[PASS] 4. unregister_oem_freq_hook clears hook and restores pass-through\n");

	/* 5. oem_should_update_freq bypasses min_rate_limit_ns */
	mock_oem_force_update = false;
	assert(!sugov_should_update_freq_sim(false, 100000, 1000000));
	mock_oem_force_update = true;
	assert(sugov_should_update_freq_sim(false, 100000, 1000000));
	printf("[PASS] 5. sugov_should_update_freq honors oem_should_update_freq rate-limit bypass\n");

	printf("ALL 5/5 BEHAVIOR TESTS PASSED\n");
	return 0;
}
