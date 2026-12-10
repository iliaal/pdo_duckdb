#ifndef PDO_DUCKDB_SQL_H
#define PDO_DUCKDB_SQL_H

#include "php.h"
#include "Zend/zend_smart_str.h"

typedef enum {
	PDO_DUCKDB_SQL_PARAMS_NONE,
	PDO_DUCKDB_SQL_PARAMS_POSITIONAL,
	PDO_DUCKDB_SQL_PARAMS_NAMED
} pdo_duckdb_sql_param_style;

typedef struct {
	size_t offset;
	size_t length;
	size_t index;
	bool numeric;
} pdo_duckdb_sql_placeholder;

typedef struct {
	zend_string *value;
	bool quote;
	bool blob;
} pdo_duckdb_sql_binding;

typedef struct {
	zend_string *sql;
	HashTable names;
	HashTable native_names;
	HashTable native_positions;
	pdo_duckdb_sql_placeholder *placeholders;
	pdo_duckdb_sql_placeholder *native_placeholders;
	size_t occurrence_count;
	size_t occurrence_capacity;
	size_t parameter_count;
	size_t binding_count;
	size_t native_occurrence_count;
	size_t native_occurrence_capacity;
	size_t native_parameter_count;
	size_t native_next_position;
	pdo_duckdb_sql_param_style style;
	bool legacy_parser;
	bool has_dollar_parameters;
	bool has_named_dollar_parameters;
	bool is_attach;
} pdo_duckdb_sql_plan;

/* The plan and its strings are request-owned; errors are caller-owned strings. */
pdo_duckdb_sql_plan *pdo_duckdb_sql_plan_create(zend_string *sql, bool legacy_parser, zend_string **error);
void pdo_duckdb_sql_plan_destroy(pdo_duckdb_sql_plan *plan);
zend_string *pdo_duckdb_sql_native(const pdo_duckdb_sql_plan *plan);
zend_string *pdo_duckdb_sql_parse_probe(const pdo_duckdb_sql_plan *plan);
size_t pdo_duckdb_sql_binding_slot(const pdo_duckdb_sql_plan *plan, zend_ulong position);
zend_string *pdo_duckdb_sql_expand(const pdo_duckdb_sql_plan *plan,
	const pdo_duckdb_sql_binding *values, size_t count, zend_string **error);
void pdo_duckdb_sql_append_quoted_long(smart_str *output, const char *data, size_t length);

/* Append data as a single-quoted SQL string literal, doubling embedded quotes.
 * Short input reserves the worst case and is written in one pass; longer input
 * counts quotes first so it reserves exactly and copies runs between them. */
static zend_always_inline void pdo_duckdb_sql_append_quoted(smart_str *output, const char *data, size_t length)
{
	if (length > 64) {
		pdo_duckdb_sql_append_quoted_long(output, data, length);
		return;
	}
	smart_str_alloc(output, length * 2 + 2, false);
	char *start = ZSTR_VAL(output->s) + ZSTR_LEN(output->s), *out = start;
	*out++ = '\'';
	for (size_t i = 0; i < length; i++) {
		*out++ = data[i];
		if (data[i] == '\'') {
			*out++ = '\'';
		}
	}
	*out++ = '\'';
	ZSTR_LEN(output->s) += (size_t)(out - start);
}

#endif
