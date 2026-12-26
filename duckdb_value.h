#ifndef PDO_DUCKDB_VALUE_H
#define PDO_DUCKDB_VALUE_H

#include "php.h"
#include <duckdb.h>

/* Writes the string a scalar column returns for a non-NULL cell. Returns false,
 * with result untouched, for a type or value it does not format. */
bool pdo_duckdb_fast_col_to_string(duckdb_type tid, duckdb_logical_type lt, void *data, idx_t row, zval *result);
zend_result pdo_duckdb_value_is_structured(duckdb_logical_type type, bool *out, zend_string **error);
/* *type_text caches the column's type declaration for the wrappers; the caller
 * starts it at NULL and releases it. */
zend_result pdo_duckdb_value_native_column(duckdb_vector vector, idx_t row, idx_t row_count,
		zend_string **type_text, zval *out, zend_string **error);
zend_result pdo_duckdb_value_render(duckdb_vector vector, idx_t row, idx_t row_count,
		zval *out, zend_string **error);

#endif
