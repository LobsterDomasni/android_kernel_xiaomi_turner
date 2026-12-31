/* SPDX-License-Identifier: GPL-2.0 */
#ifndef TURNER_MP_CSV_H
#define TURNER_MP_CSV_H

/* Keep the firmware intact. Each lookup starts at the same buffer. */
static const char *mp_find(const char *csv, const char *name)
{
	const char *p = csv;
	size_t n = strlen(name);

	while ((p = strstr(p, name))) {
		if ((p == csv || p[-1] == '\n' || p[-1] == '\r') &&
		    (!p[n] || p[n] == ',' || p[n] == ' ' || p[n] == '\t' ||
		     p[n] == '\r' || p[n] == '\n'))
			return p + n;
		p++;
	}
	return NULL;
}

static int mp_number(const char *p, int32_t *value)
{
	const char *start;
	char *end;
	long v;

	while (*p == ' ' || *p == '\t')
		p++;
	start = p + (*p == '-' || *p == '+');
	end = (char *)start;
	while (*end >= '0' && *end <= '9')
		end++;
	if (end == start)
		return -1;
	while (start < end && *start == '0')
		start++;
	if (end - start > 10)
		return -1;
	v = simple_strtol(p + (*p == '+'), &end, 10);
	while (*end == ' ' || *end == '\t')
		end++;
	if ((*end && *end != ',' && *end != '\r' && *end != '\n') ||
	    v < -2147483648L || v > 2147483647L)
		return -1;
	*value = v;
	return 0;
}

static int mp_scalar(const char *csv, const char *name, int32_t *value)
{
	const char *p = mp_find(csv, name);

	if (!p)
		return -1;
	while (*p == ' ' || *p == '\t')
		p++;
	if (*p++ != ',')
		return -1;
	if (p[strcspn(p, ",\r\n")] == ',')
		return -1;
	return mp_number(p, value);
}

/* Turner MP file rows have 360 bytes for AIN and 504 for criteria. */
static int mp_matrix(const char *csv, const char *name, void *target,
		     unsigned int cols, unsigned int rows, unsigned int capacity,
		     bool ain, bool commit)
{
	const char *p = mp_find(csv, name);
	char line[505];
	unsigned int y, x;
	size_t limit = ain ? 361 : sizeof(line);

	if (!p || !cols || !rows || cols > capacity / rows)
		return -1;
	while (*p && *p != '\n' && *p != '\r')
		p++;
	for (y = 0; y < rows; y++) {
		size_t len = 0, available;
		char *rest = line;

		while (*p == '\r' || *p == '\n')
			p++;
		available = strnlen(p, limit);
		while (len < available && p[len] != '\n' && p[len] != '\r')
			len++;
		if (!len || len == limit)
			return -1;
		memcpy(line, p, len);
		line[len] = '\0';
		p += len;
		for (x = 0; x < cols; x++) {
			char *token = strsep(&rest, ",");
			int32_t v;

			if (!token || mp_number(token, &v) || (ain && (v < 0 || v > 255)))
				return -1;
			if (commit) {
				if (ain)
					((uint8_t *)target)[y * cols + x] = v;
				else
					((int32_t *)target)[y * cols + x] = v;
			}
		}
		while (rest && (*rest == ' ' || *rest == '\t'))
			rest++;
		if (rest && *rest)
			return -1;
	}
	return 0;
}
#endif
