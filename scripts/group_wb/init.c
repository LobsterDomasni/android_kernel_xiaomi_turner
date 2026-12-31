// SPDX-License-Identifier: GPL-2.0
/* Freestanding AArch64 PID 1 for a disposable QEMU guest only. */
typedef unsigned long U;
static long call(long n, long a, long b, long c, long d, long e, long f)
{
	register long x0 asm("x0") = a, x1 asm("x1") = b, x2 asm("x2") = c,
			 x3 asm("x3") = d, x4 asm("x4") = e, x5 asm("x5") = f,
			 x8 asm("x8") = n;
	asm volatile("svc 0"
		     : "+r"(x0)
		     : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8)
		     : "memory", "cc");
	return x0;
}
#define S(n, a, b, c, d, e, f)                                                 \
	call(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e),         \
	     (long)(f))
#define open(p, m) S(56, -100, p, m, 0, 0, 0)
#define close(f) S(57, f, 0, 0, 0, 0, 0)
#define mk(p, m, v) S(33, -100, p, m | 0600, v, 0, 0)
static int out;
static int len(const char *s)
{
	int i = 0;
	while (s[i])
		i++;
	return i;
}
static void say(const char *s) { S(64, out, s, len(s), 0, 0, 0); }
static void num(long v)
{
	if (v < 0) {
		say("-");
		v = -v;
	}
	if (v >= 10)
		num(v / 10);
	char c[2] = {'0' + v % 10, 0};
	say(c);
}
static void stop(void)
{
	S(142, 0xfee1dead, 672274793, 0x4321fedc, 0, 0, 0);
	for (;;)
		;
}
static long ok(long r, const char *s)
{
	if (r < 0) {
		say("FAIL ");
		say(s);
		say(" ");
		num(r);
		say("\n");
		stop();
	}
	return r;
}
static void put(const char *p, const char *s)
{
	long f = ok(open(p, 1), p);
	long n = ok(S(64, f, s, len(s), 0, 0, 0), p);
	if (n != len(s))
		ok(-1, p);
	close(f);
}
static char buf[1024];
static char *show(const char *p)
{
	long f = ok(open(p, 0), p);
	long n = ok(S(63, f, buf, sizeof(buf) - 1, 0, 0, 0), p);
	buf[n] = 0;
	close(f);
	say(p);
	say(" ");
	say(buf);
	return buf;
}
static int parse(char **s)
{
	int n = 0;
	while (**s == ' ' || **s == '\t')
		(*s)++;
	while (**s >= '0' && **s <= '9')
		n = n * 10 + *(*s)++ - '0';
	return n;
}
static void load(const char *p, const char *args)
{
	long f = ok(open(p, 0), p);
	ok(S(273, f, args, 0, 0, 0, 0), p);
	close(f);
}
#define Z "/sys/block/zram0/"
#ifndef MODE
#define MODE 0
#endif
#define N 256
static unsigned value(unsigned seed, unsigned i)
{
	if (MODE == 7 || (MODE == 8 && (i / 1024) % 3 == 1)) {
		unsigned v = (i + seed) * 0x9e3779b9u;
		v = (v ^ (v >> 16)) * 0x85ebca6bu;
		return v ^ (v >> 13);
	}
	return (seed + i / 1024) * 65537 + (i % 17);
}
static unsigned *fill(const char *path, unsigned seed)
{
	ok(S(34, -100, path, 0755, 0, 0, 0), path);
	put(seed == 1 ? "/cg/a/tasks" : "/cg/b/tasks", "1");
	unsigned *p = (unsigned *)ok(S(222, 0, N * 4096, 3, 34, -1, 0), "mmap");
	for (unsigned i = 0; i < N * 1024; i++)
		p[i] = value(seed, i);
	ok(S(233, p, N * 4096, 21, 0, 0, 0), "MADV_PAGEOUT");
	return p;
}
static void verify(volatile unsigned *p, unsigned seed)
{
	for (unsigned i = 0; i < N * 1024; i++)
		if (p[i] != value(seed, i))
			ok(-1, "contents");
}
static int stats(int read)
{
	char *p = show(Z "bd_stat");
	parse(&p);
	int r = parse(&p);
	return read ? r : parse(&p);
}
static unsigned header[1024];
void _start(void)
{
	mk("/dev/tty", 0020000, 204 << 8 | 64);
	out = open("/dev/tty", 2);
	say("GROUP TEST start\n");
	ok(S(40, "proc", "/proc", "proc", 0, 0, 0), "proc");
	ok(S(40, "sysfs", "/sys", "sysfs", 0, 0, 0), "sys");
	ok(S(40, "none", "/cg", "cgroup", 0, "memory", 0), "memcg");
	load("/zsmalloc.ko", "");
	load("/zram.ko", MODE == 3 ? "" : "group_wb_lab=1");
	if (MODE == 3) {
		ok(S(34, -100, "/cg/a", 0755, 0, 0, 0), "mkdir");
		if (open("/cg/a/memory.xswapd.swapout", 1) != -2)
			ok(-1, "runtime gate");
		say("PASS runtime gate\n");
		stop();
	}
	char *p = show(Z "dev");
	int major = parse(&p);
	ok(mk("/dev/zram0", 0060000, major << 8), "zram0");
	ok(mk("/dev/ram0", 0060000, 256), "ram0");
	put(Z "backing_dev", "/dev/ram0");
	put(Z "disksize", "33554432");
	put(Z "writeback_limit_enable", "1");
	put(Z "writeback_limit", MODE == 6 ? "2" : MODE == 2 ? "17" : "512");
	long f = ok(open("/dev/zram0", 2), "open");
	header[256] = 1;
	header[257] = 8191;
	for (int i = 0; i < 10; i++)
		((char *)header)[4086 + i] = "SWAPSPACE2"[i];
	ok(S(64, f, header, 4096, 0, 0, 0), "header");
	close(f);
	ok(S(224, "/dev/zram0", 0, 0, 0, 0, 0), "swapon");
	unsigned *a = fill("/cg/a", 1), *b = fill("/cg/b", 900);
	show("/proc/swaps");
	show(Z "mm_stat");
	stats(0);
	const char *ctl = "/cg/a/memory.xswapd.swapout";
	if (MODE == 2 || MODE == 6) {
		long fd = ok(open(ctl, 1), ctl);
		if (S(64, fd, "100 1", 5, 0, 0, 0) != -122)
			ok(-1, "EDQUOT");
		close(fd);
	} else
		put(ctl, (MODE == 1 || MODE == 5) ? "50 1" : "100 1");
	int w = stats(0);
	if (MODE == 8 ? (w < 85 || w >= N) : MODE == 6 ? w != 2 : MODE == 4 || MODE == 5 ? (w <= 0 || w >= N / 2) :
	    MODE == 2 ? w != 17 : MODE == 1 ? (w <= 0 || w >= N) : w != N)
		ok(-1, "group writes");
	verify(b, 900);
	if (stats(1))
		ok(-1, "foreign read");
	verify(a, 1);
	int reads = stats(1);
	if (MODE == 8 ? (reads < w || reads > N) : reads != w)
		ok(-1, "read count");
	p = show(Z "writeback_limit");
	if (parse(&p) != ((MODE == 2 || MODE == 6) ? 0 : 512 - w))
		ok(-1, "quota accounting");
	if (MODE >= 4) {
		ok(S(225, "/dev/zram0", 0, 0, 0, 0, 0), "swapoff");
		p = show(Z "bd_stat");
		if (parse(&p))
			ok(-1, "blocks retained after swapoff");
		verify(a, 1);
		verify(b, 900);
	}
	if (MODE == 4) {
		ok(S(224, "/dev/zram0", 0, 0, 0, 0, 0), "second swapon");
		for (unsigned i = 0; i < N * 1024; i++)
			a[i] = value(57, i);
		ok(S(233, a, N * 4096, 21, 0, 0, 0), "second pageout");
		put(ctl, "100 1");
		int written = stats(0);
		if (written <= w)
			ok(-1, "second writeback");
		ok(S(225, "/dev/zram0", 0, 0, 0, 0, 0), "second swapoff");
		verify(a, 57);
		verify(b, 900);
		p = show(Z "bd_stat");
		if (parse(&p) || parse(&p) != written)
			ok(-1, "second release or stale cache");
		say("PASS second cycle and release\n");
	}
	say("PASS group roundtrip\n");
	stop();
}
