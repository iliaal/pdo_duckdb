#include <string.h>

#include "pdo_duckdb_clock.h"

int main(void)
{
	static const struct {
		int hour, minute, second;
		const char *expected;
	} cases[] = {
		{0, 0, 0, "00:00:00"},
		{1, 2, 3, "01:02:03"},
		{24, 0, 0, "24:00:00"},
		{99, 99, 99, "99:99:99"},
		{100, 2, 3, "100:02:03"},
		{1, 100, 3, "01:100:03"},
		{1, 2, 100, "01:02:100"},
		{-1, 2, 3, "-1:02:03"},
		{1, -1, 3, "01:-1:03"},
		{1, 2, -1, "01:02:-1"},
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		char buf[32];
		size_t len = pdo_duckdb_format_clock(buf, cases[i].hour, cases[i].minute, cases[i].second);

		if (len != strlen(cases[i].expected) || memcmp(buf, cases[i].expected, len) != 0) {
			fprintf(stderr, "Clock fixture %zu: got %.*s, expected %s\n",
				i, (int)len, buf, cases[i].expected);
			return 1;
		}
	}
	puts("Clock formatter fallback fixtures passed");
	return 0;
}
