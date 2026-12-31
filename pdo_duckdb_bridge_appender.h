#ifndef PDO_DUCKDB_BRIDGE_APPENDER_H
#define PDO_DUCKDB_BRIDGE_APPENDER_H

#include "pdo_duckdb_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Zero segments select main; one is literal; multiple segments select a GA nested schema. */
/* On success, use duckdb_appender_destroy() to release the returned v1 C API handle. */
pdd_bridge_status pdd_bridge_appender_create(duckdb_connection connection,
    const pdd_bridge_bytes *schema_segments, size_t schema_count, pdd_bridge_bytes table,
    duckdb_appender *out, pdd_bridge_error *error);

/* The cast a native append applies, without an appender to invalidate. Free out with duckdb_destroy_value(). */
pdd_bridge_status pdd_bridge_appender_cast(duckdb_value input, duckdb_logical_type type,
    duckdb_value *out, pdd_bridge_error *error);

typedef union {
    int64_t integer;
    double floating;
} pdd_bridge_number;

/* Build a LIST, or an ARRAY when fixed, of BOOLEAN, FLOAT, DOUBLE or an integer type of up to 64 bits.
 * numbers holds count elements, floating for FLOAT and DOUBLE; the caller checks that each fits the type.
 * Any integer but 0 is a true BOOLEAN.
 * A true nulls[i] makes element i NULL. Free out with duckdb_destroy_value(). */
pdd_bridge_status pdd_bridge_appender_numbers(duckdb_logical_type element, bool fixed,
    const pdd_bridge_number *numbers, const bool *nulls, idx_t count, duckdb_value *out, pdd_bridge_error *error);

/* Build a LIST, ARRAY, STRUCT or MAP, casting each child as duckdb_create_list_value() and its siblings would.
 * Takes over the contents of keys and values, which still need duckdb_destroy_value(), even on failure.
 * keys is only for a MAP; the caller makes sure that no two are equal and none is NULL.
 * Free out with duckdb_destroy_value(). */
pdd_bridge_status pdd_bridge_appender_nested(duckdb_logical_type type, duckdb_value *keys, duckdb_value *values,
    idx_t count, duckdb_value *out, pdd_bridge_error *error);

/* Fails with DuckDB's own message unless the connection can cast this valid UTF-8 text to JSON. */
pdd_bridge_status pdd_bridge_appender_check_json(duckdb_connection connection, const char *data, size_t length,
    pdd_bridge_error *error);

#ifdef __cplusplus
}
#endif

#endif
