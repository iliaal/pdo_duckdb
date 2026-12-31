#ifndef PDO_DUCKDB_BRIDGE_TYPES_H
#define PDO_DUCKDB_BRIDGE_TYPES_H

#include "pdo_duckdb_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pdd_bridge_value pdd_bridge_value;
typedef struct {
    idx_t *path;
    idx_t path_length;
    pdd_bridge_bytes collation;
} pdd_bridge_type_annotation;
typedef struct {
    pdd_bridge_type_annotation *entries;
    idx_t count;
} pdd_bridge_annotations;

/* Copies the native C API result name; release with pdd_bridge_bytes_free. */
pdd_bridge_status pdd_bridge_c_result_column_name(duckdb_result *result, idx_t column, pdd_bridge_bytes *out,
                                                 pdd_bridge_error *error);
pdd_bridge_status pdd_bridge_type_declaration(duckdb_logical_type type, pdd_bridge_bytes *out,
                                             pdd_bridge_error *error);
pdd_bridge_status pdd_bridge_type_alias(duckdb_logical_type type, pdd_bridge_bytes *out, pdd_bridge_error *error);
/* Owns its entries, ordinal paths, and collation bytes; release with annotations_free. */
pdd_bridge_status pdd_bridge_type_annotations(duckdb_logical_type type, pdd_bridge_annotations *out,
                                              pdd_bridge_error *error);
void pdd_bridge_annotations_free(pdd_bridge_annotations *annotations);
pdd_bridge_status pdd_bridge_type_variant(duckdb_logical_type *out, pdd_bridge_error *error);
/* Whether the engine quotes a scalar UNION member rendered inside a LIST, ARRAY, STRUCT, or MAP (DuckDB 2.0.1+). */
bool pdd_bridge_union_members_quoted(void);
pdd_bridge_status pdd_bridge_type_is_tuple(duckdb_logical_type type, bool *out, pdd_bridge_error *error);
pdd_bridge_status pdd_bridge_type_field_name(duckdb_logical_type type, idx_t field, pdd_bridge_bytes *out,
                                            pdd_bridge_error *error);

/* Read a valid, in-bounds BOOL or signed/unsigned-through-32-bit integer
 * (or BIGINT) from a flat vector. Non-flat vectors and other types return false. */
bool pdd_bridge_value_flat_integer(duckdb_vector vector, idx_t row, int64_t *out);

/* Borrow BOOLEAN, TINYINT, UTINYINT, SMALLINT, USMALLINT, INTEGER,
 * UINTEGER, BIGINT, FLOAT or DOUBLE storage for the vector's lifetime.
 * UINTEGER and BIGINT require allow_wide (a caller with 64-bit integers).
 * The caller verifies row bounds and
 * validity. Non-flat or other types return INVALID. */
duckdb_type pdd_bridge_value_flat_numeric_data(duckdb_vector vector, bool allow_wide, const void **out);

/* Write a FLOAT or DOUBLE as DuckDB's cast to VARCHAR does, without a
 * terminator, and return the length: 0 on an exception or when the text is
 * longer than PDD_BRIDGE_FLOAT_TEXT_MAX, the size of out. */
#define PDD_BRIDGE_FLOAT_TEXT_MAX 32
size_t pdd_bridge_float_text(float value, char *out);
size_t pdd_bridge_double_text(double value, char *out);

/* row_count is the containing chunk's size, not vector capacity. */
pdd_bridge_status pdd_bridge_value_from_vector(duckdb_vector vector, idx_t row, idx_t row_count,
                                               pdd_bridge_value **out, pdd_bridge_error *error);
pdd_bridge_status pdd_bridge_value_from_c(duckdb_value value, pdd_bridge_value **out, pdd_bridge_error *error);
pdd_bridge_status pdd_bridge_value_to_c(const pdd_bridge_value *value, duckdb_value *out, pdd_bridge_error *error);
void pdd_bridge_value_destroy(pdd_bridge_value **value);
pdd_bridge_status pdd_bridge_value_type(const pdd_bridge_value *value, duckdb_logical_type *out,
                                        pdd_bridge_error *error);
pdd_bridge_status pdd_bridge_value_is_null(const pdd_bridge_value *value, bool *out, pdd_bridge_error *error);
/* A NULL connection uses DuckDB's default canonical renderer, matching duckdb_get_varchar. */
pdd_bridge_status pdd_bridge_value_render(const pdd_bridge_value *value, duckdb_connection connection,
                                          pdd_bridge_bytes *out, bool *is_null, pdd_bridge_error *error);
/* Preserve hexadecimal GEOMETRY WKB and encoded VARIANT container shape/order at every depth. */
pdd_bridge_status pdd_bridge_value_render_pdo(const pdd_bridge_value *value, duckdb_connection connection,
                                              pdd_bridge_bytes *out, bool *is_null, pdd_bridge_error *error);
pdd_bridge_status pdd_bridge_value_string(const pdd_bridge_value *value, pdd_bridge_bytes *out,
                                          pdd_bridge_error *error);
/* Borrow raw VARCHAR/BLOB bytes from a valid, in-bounds flat vector row.
 * The caller copies them before the vector changes. */
bool pdd_bridge_value_flat_string(duckdb_vector vector, idx_t row, const char **data, size_t *length);
/* Borrow flat, unaliased VARCHAR/BLOB storage. Aliases (including JSON)
 * and non-flat vectors require the existing per-value conversion. */
bool pdd_bridge_value_flat_string_data(duckdb_vector vector, const void **out);
/* Borrow flat, unaliased UUID, wide integer or temporal storage for scalar string formatting. */
duckdb_type pdd_bridge_value_flat_formatted_data(duckdb_vector vector, const void **out);
/* Borrow flat unaliased ENUM indices and their flat dictionary labels for
 * the vector's lifetime. Returns the unsigned physical index type. */
duckdb_type pdd_bridge_value_flat_enum_data(duckdb_vector vector, const void **indices,
                                           const void **labels, idx_t *size);
/* Borrow flat, unaliased DECIMAL storage with valid precision and scale. */
bool pdd_bridge_value_flat_decimal_data(duckdb_vector vector, const void **out);
/* MAP children are entry STRUCTs (key, value); UNION children are its numeric tag and active value. */
pdd_bridge_status pdd_bridge_value_child_count(const pdd_bridge_value *value, idx_t *out, pdd_bridge_error *error);
pdd_bridge_status pdd_bridge_value_child(const pdd_bridge_value *value, idx_t index, pdd_bridge_value **out,
                                         pdd_bridge_error *error);
pdd_bridge_status pdd_bridge_value_cast(const pdd_bridge_value *value, duckdb_logical_type type,
                                       duckdb_connection connection, pdd_bridge_value **out, pdd_bridge_error *error);
/* Strings retain their declared scalar type when cast to VARIANT; they are never parsed as JSON. */
pdd_bridge_status pdd_bridge_value_struct(const pdd_bridge_bytes *names, pdd_bridge_value *const *children,
                                          idx_t count, bool tuple, pdd_bridge_value **out, pdd_bridge_error *error);
pdd_bridge_status pdd_bridge_value_list(duckdb_logical_type child_type, pdd_bridge_value *const *children,
                                        idx_t count, pdd_bridge_value **out, pdd_bridge_error *error);

#ifdef __cplusplus
}
#endif
#endif
