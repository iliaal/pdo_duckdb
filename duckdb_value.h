#ifndef PDO_DUCKDB_VALUE_H
#define PDO_DUCKDB_VALUE_H

#include "php.h"
#include <duckdb.h>

/* tid is one of the TIMESTAMP types and buf holds 64 bytes. Returns false for
 * infinities, years before 1 and second or millisecond values outside the
 * microsecond range. */
bool pdo_duckdb_format_timestamp(duckdb_type tid, void *data, idx_t row, char *buf, size_t *out_len);
zend_result pdo_duckdb_value_is_structured(duckdb_logical_type type, bool *out, zend_string **error);
zend_result pdo_duckdb_value_native_column(duckdb_vector vector, idx_t row, idx_t row_count,
		zval *out, zend_string **error);
zend_result pdo_duckdb_value_render(duckdb_vector vector, idx_t row, idx_t row_count,
		zval *out, zend_string **error);

#endif
