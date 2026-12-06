#ifndef PDO_DUCKDB_CLOCK_H
#define PDO_DUCKDB_CLOCK_H

#include <stddef.h>
#include <stdio.h>

static void pdo_duckdb_write_two_digits(char *buf, unsigned int value)
{
	buf[0] = '0' + value / 10;
	buf[1] = '0' + value % 10;
}

static size_t pdo_duckdb_format_clock(char *buf, int hour, int minute, int second)
{
	/* Keep the existing formatting for values outside the two-digit range. */
	if ((unsigned int)hour >= 100 || (unsigned int)minute >= 100 || (unsigned int)second >= 100) {
		return (size_t)snprintf(buf, 32, "%02d:%02d:%02d", hour, minute, second);
	}
	pdo_duckdb_write_two_digits(buf, hour);
	buf[2] = ':';
	pdo_duckdb_write_two_digits(buf + 3, minute);
	buf[5] = ':';
	pdo_duckdb_write_two_digits(buf + 6, second);
	return 8;
}

#endif
