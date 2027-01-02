/*
  +----------------------------------------------------------------------+
  | Copyright (c) 2026, Ilia Alshanetsky                                 |
  | Copyright (c) 2026, Advanced Internet Designs Inc.                   |
  +----------------------------------------------------------------------+
  | This source file is subject to the BSD 3-Clause license that is      |
  | bundled with this package in the file LICENSE.                       |
  +----------------------------------------------------------------------+
  | Author: Ilia Alshanetsky <ilia@ilia.ws>                              |
  +----------------------------------------------------------------------+
*/

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "php.h"
#include "php_ini.h"
#include "ext/standard/info.h"
#include "ext/pdo/php_pdo.h"
#include "ext/pdo/php_pdo_driver.h"
#include "ext/pdo/php_pdo_error.h"
#include "zend_smart_str.h"
#include "php_pdo_duckdb.h"
#include "php_pdo_duckdb_int.h"
#include "pdo_duckdb_bridge_types.h"
#include "pdo_duckdb_clock.h"
#include "duckdb_value.h"
#include <inttypes.h>

#if defined(__SIZEOF_INT128__) && !defined(_MSC_VER)
# define PDO_DUCKDB_HAVE_INT128 1
#else
# define PDO_DUCKDB_HAVE_INT128 0
#endif

static pdo_duckdb_nested_render_type *pdo_duckdb_nested_render_type_build(
	duckdb_type tid, duckdb_logical_type lt, bool owns_lt);
static void pdo_duckdb_nested_render_type_destroy(pdo_duckdb_nested_render_type *type);
#define PDO_DUCKDB_LOB_MAX_BYTES ((size_t)67108864)

#ifdef HAVE_DUCKDB_V2
/* Unknown vector layouts must be rejected before PDO reads any column. */
static bool pdo_duckdb_type_decodable(duckdb_type tid)
{
#ifdef PDO_DUCKDB_TEST_UNDECODABLE_TYPE
	if (tid == PDO_DUCKDB_TEST_UNDECODABLE_TYPE) {
		return false;
	}
#endif
	switch (tid) {
		case DUCKDB_TYPE_BOOLEAN:
		case DUCKDB_TYPE_TINYINT:
		case DUCKDB_TYPE_SMALLINT:
		case DUCKDB_TYPE_INTEGER:
		case DUCKDB_TYPE_BIGINT:
		case DUCKDB_TYPE_UTINYINT:
		case DUCKDB_TYPE_USMALLINT:
		case DUCKDB_TYPE_UINTEGER:
		case DUCKDB_TYPE_UBIGINT:
		case DUCKDB_TYPE_HUGEINT:
		case DUCKDB_TYPE_UHUGEINT:
		case DUCKDB_TYPE_FLOAT:
		case DUCKDB_TYPE_DOUBLE:
		case DUCKDB_TYPE_DATE:
		case DUCKDB_TYPE_TIME:
		case DUCKDB_TYPE_TIME_TZ:
		case DUCKDB_TYPE_TIME_NS:
		case DUCKDB_TYPE_TIMESTAMP:
		case DUCKDB_TYPE_TIMESTAMP_TZ:
		case DUCKDB_TYPE_TIMESTAMP_S:
		case DUCKDB_TYPE_TIMESTAMP_MS:
		case DUCKDB_TYPE_TIMESTAMP_NS:
		case DUCKDB_TYPE_TIMESTAMP_TZ_NS:
		case DUCKDB_TYPE_INTERVAL:
		case DUCKDB_TYPE_UUID:
		case DUCKDB_TYPE_DECIMAL:
		case DUCKDB_TYPE_ENUM:
		case DUCKDB_TYPE_VARCHAR:
		case DUCKDB_TYPE_BLOB:
		case DUCKDB_TYPE_BIT:
		case DUCKDB_TYPE_BIGNUM:
		case DUCKDB_TYPE_GEOMETRY:
		case DUCKDB_TYPE_VARIANT:
		case DUCKDB_TYPE_LIST:
		case DUCKDB_TYPE_ARRAY:
		case DUCKDB_TYPE_STRUCT:
		case DUCKDB_TYPE_MAP:
		case DUCKDB_TYPE_UNION:
		/* Only ever NULL cells. */
		case DUCKDB_TYPE_SQLNULL:
			return true;
		default:
			return false;
	}
}

# define PDO_DUCKDB_TYPE_OPAQUE(tid) (!pdo_duckdb_type_decodable(tid))
#else
# define PDO_DUCKDB_TYPE_OPAQUE(tid) false
#endif

/* Avoid per-cell vector lookups. Publish only complete entries; invalidate on
 * chunk destruction because DuckDB can reuse addresses. Readers check S->chunk,
 * and fetch repopulates on every load. TLS buffers use malloc and grow on demand. */
typedef struct {
	duckdb_data_chunk chunk;	/* identity key; NULL when empty */
	idx_t ncols;			/* column count at load time */
	idx_t cap;			/* allocated slots */
	void *blob;			/* single buffer holding all three arrays */
	duckdb_vector *vecs;
	void **datas;
	uint64_t **validities;
} pdo_duckdb_chunk_cache;

ZEND_TLS pdo_duckdb_chunk_cache pdo_duckdb_tls_chunk_cache;

static void pdo_duckdb_chunk_cache_invalidate(duckdb_data_chunk chunk)
{
	if (chunk && pdo_duckdb_tls_chunk_cache.chunk == chunk) {
		pdo_duckdb_tls_chunk_cache.chunk = NULL;
	}
}

static bool pdo_duckdb_chunk_cache_load(pdo_duckdb_stmt *S)
{
	pdo_duckdb_chunk_cache *c = &pdo_duckdb_tls_chunk_cache;
	size_t stride = sizeof(duckdb_vector) + sizeof(void *) + sizeof(uint64_t *);
	idx_t n, i;

	c->chunk = NULL;
	c->ncols = 0;
	if (!S->chunk) {
		return false;
	}
	n = duckdb_data_chunk_get_column_count(S->chunk);
	if (n > c->cap) {
		void *blob;

		if ((uint64_t)n > (uint64_t)SIZE_MAX / (uint64_t)stride) {
			return false;
		}
		blob = realloc(c->blob, (size_t)n * stride);
		if (!blob) {
			return false;
		}
		c->blob = blob;
		c->cap = n;
		c->vecs = (duckdb_vector *)blob;
		c->datas = (void **)((char *)blob + (size_t)n * sizeof(duckdb_vector));
		c->validities = (uint64_t **)((char *)blob
			+ (size_t)n * (sizeof(duckdb_vector) + sizeof(void *)));
	}
	for (i = 0; i < n; i++) {
		duckdb_vector v = duckdb_data_chunk_get_vector(S->chunk, i);

		c->vecs[i] = v;
		c->datas[i] = duckdb_vector_get_data(v);
		c->validities[i] = duckdb_vector_get_validity(v);
	}
	c->ncols = n;
	c->chunk = S->chunk;
	return true;
}

/* Cache DECIMAL metadata and ENUM labels to avoid per-cell C-API allocations.
 * One statement owns the entry; evicted statements use the generic renderer.
 * ENUM labels use malloc because the TLS storage can outlive a request. */
typedef struct {
	bool is_decimal;
	uint8_t dec_width;
	uint8_t dec_scale;
	duckdb_type dec_internal;
	bool is_enum;
	duckdb_type enum_internal;
	char **enum_vals;		/* malloc'd copies, enum_size slots */
	size_t *enum_lens;
	uint64_t enum_size;
} pdo_duckdb_col_aux;

typedef struct {
	pdo_duckdb_stmt *owner;	/* statement the entry was built for */
	idx_t ncols;
	idx_t cap;
	pdo_duckdb_col_aux *cols;	/* malloc'd, cap slots */
} pdo_duckdb_col_aux_cache;

ZEND_TLS pdo_duckdb_col_aux_cache pdo_duckdb_tls_col_aux;

static void pdo_duckdb_col_aux_free_content(void)
{
	pdo_duckdb_col_aux_cache *a = &pdo_duckdb_tls_col_aux;
	idx_t c;

	if (!a->cols) {
		return;
	}
	for (c = 0; c < a->ncols; c++) {
		uint64_t i;

		for (i = 0; i < a->cols[c].enum_size; i++) {
			free(a->cols[c].enum_vals[i]);
		}
		free(a->cols[c].enum_vals);
		free(a->cols[c].enum_lens);
		a->cols[c].enum_vals = NULL;
		a->cols[c].enum_lens = NULL;
		a->cols[c].enum_size = 0;
		a->cols[c].is_decimal = false;
		a->cols[c].is_enum = false;
	}
}

/* Release the entry when its owner resets (execute/dtor/cursor close). Kept
 * as a buffer for reuse; only the content is freed. */
static void pdo_duckdb_col_aux_release(pdo_duckdb_stmt *S)
{
	pdo_duckdb_col_aux_cache *a = &pdo_duckdb_tls_col_aux;

	if (a->owner == S) {
		pdo_duckdb_col_aux_free_content();
		a->owner = NULL;
		a->ncols = 0;
	}
}

static pdo_duckdb_col_aux *pdo_duckdb_col_aux_for(pdo_duckdb_stmt *S, idx_t colno)
{
	pdo_duckdb_col_aux_cache *a = &pdo_duckdb_tls_col_aux;
	pdo_duckdb_col_aux *aux;

	if (a->owner != S || !a->cols || colno >= a->ncols) {
		return NULL;
	}
	aux = &a->cols[colno];
	if (!aux->is_decimal && !aux->is_enum) {
		return NULL;
	}
	return aux;
}

/* Release malloc-backed TLS buffers at shutdown. Safe between reads: callers
 * revalidate cache ownership and fall back to direct reads on a miss. */
void pdo_duckdb_tls_caches_shutdown(void)
{
	pdo_duckdb_chunk_cache *c = &pdo_duckdb_tls_chunk_cache;
	pdo_duckdb_col_aux_cache *a = &pdo_duckdb_tls_col_aux;

	pdo_duckdb_col_aux_free_content();
	free(a->cols);
	a->cols = NULL;
	a->cap = 0;
	a->ncols = 0;
	a->owner = NULL;

	free(c->blob);
	c->blob = NULL;
	c->vecs = NULL;
	c->datas = NULL;
	c->validities = NULL;
	c->cap = 0;
	c->ncols = 0;
	c->chunk = NULL;
}

static void pdo_duckdb_stmt_cache_col_aux(pdo_duckdb_stmt *S);
static int pdo_duckdb_stmt_bind_failure(pdo_stmt_t *stmt);

/* {{{ Unsupported-type probes
 *
 * get_col runs inside PDO
 * core's column loop, where reporting the error can run userland while core
 * still holds fetch state, so the fetcher rejects unknown non-NULL types before
 * any column is read. Probes mirror the nested vector traversal and use
 * malloc, so building them cannot bail out on memory_limit. */

/* Stands in for a subtree whose probe could not be allocated: any non-NULL
 * cell is treated as unsupported. */
#ifdef HAVE_DUCKDB_V2
static pdo_duckdb_variant_probe pdo_duckdb_variant_probe_any = { DUCKDB_TYPE_VARIANT, 0, 0, NULL, DUCKDB_TYPE_INVALID };

/* The opaque_type of the leaf that made the last probe hit; INVALID for the
 * allocation-failure stand-in. */
ZEND_TLS duckdb_type pdo_duckdb_tls_probe_hit_type;
#else
static pdo_duckdb_variant_probe pdo_duckdb_variant_probe_any = { DUCKDB_TYPE_VARIANT, 0, 0, NULL };
#endif

static void pdo_duckdb_variant_probe_destroy(pdo_duckdb_variant_probe *p)
{
	idx_t i;

	if (!p || p == &pdo_duckdb_variant_probe_any) {
		return;
	}
	for (i = 0; i < p->child_count; i++) {
		pdo_duckdb_variant_probe_destroy(p->children[i]);
	}
	free(p->children);
	free(p);
}

static duckdb_logical_type pdo_duckdb_variant_probe_child(duckdb_type tid, duckdb_logical_type lt, idx_t i)
{
	switch (tid) {
		case DUCKDB_TYPE_LIST:   return duckdb_list_type_child_type(lt);
		case DUCKDB_TYPE_ARRAY:  return duckdb_array_type_child_type(lt);
		case DUCKDB_TYPE_MAP:    return i == 0 ? duckdb_map_type_key_type(lt) : duckdb_map_type_value_type(lt);
		case DUCKDB_TYPE_STRUCT: return duckdb_struct_type_child_type(lt, i);
		default:                 return duckdb_union_type_member_type(lt, i);
	}
}

static idx_t pdo_duckdb_variant_probe_arity(duckdb_type tid, duckdb_logical_type lt)
{
	switch (tid) {
		case DUCKDB_TYPE_LIST:
		case DUCKDB_TYPE_ARRAY:  return 1;
		case DUCKDB_TYPE_MAP:    return 2;
		case DUCKDB_TYPE_STRUCT: return duckdb_struct_type_child_count(lt);
		case DUCKDB_TYPE_UNION:  return duckdb_union_type_member_count(lt);
		default:                 return 0;
	}
}

static bool pdo_duckdb_type_has_variant(duckdb_logical_type lt)
{
	duckdb_type tid = duckdb_get_type_id(lt);
	idx_t n = pdo_duckdb_variant_probe_arity(tid, lt), i;

	if (PDO_DUCKDB_TYPE_OPAQUE(tid)) {
		return true;
	}
	for (i = 0; i < n; i++) {
		duckdb_logical_type child = pdo_duckdb_variant_probe_child(tid, lt, i);
		bool hit = pdo_duckdb_type_has_variant(child);

		duckdb_destroy_logical_type(&child);
		if (hit) {
			return true;
		}
	}
	return false;
}

static pdo_duckdb_variant_probe *pdo_duckdb_variant_probe_build(duckdb_logical_type lt)
{
	duckdb_type tid = duckdb_get_type_id(lt);
	pdo_duckdb_variant_probe *p, **children;
	idx_t n, i;
	bool any = false;

	if (PDO_DUCKDB_TYPE_OPAQUE(tid)) {
		p = calloc(1, sizeof(*p));
		if (!p) {
			return &pdo_duckdb_variant_probe_any;
		}
#ifdef HAVE_DUCKDB_V2
		p->type = DUCKDB_TYPE_VARIANT;
		p->opaque_type = tid;
#else
		p->type = tid;
#endif
		return p;
	}
	n = pdo_duckdb_variant_probe_arity(tid, lt);
	if (n == 0) {
		return NULL;
	}

	children = calloc(n, sizeof(*children));
	if (!children) {
		return pdo_duckdb_type_has_variant(lt) ? &pdo_duckdb_variant_probe_any : NULL;
	}
	for (i = 0; i < n; i++) {
		duckdb_logical_type child = pdo_duckdb_variant_probe_child(tid, lt, i);

		children[i] = pdo_duckdb_variant_probe_build(child);
		duckdb_destroy_logical_type(&child);
		any = any || children[i] != NULL;
	}
	if (!any) {
		free(children);
		return NULL;
	}

	p = calloc(1, sizeof(*p));
	if (!p) {
		for (i = 0; i < n; i++) {
			pdo_duckdb_variant_probe_destroy(children[i]);
		}
		free(children);
		return &pdo_duckdb_variant_probe_any;
	}
	p->type = tid;
	p->array_size = tid == DUCKDB_TYPE_ARRAY ? duckdb_array_type_array_size(lt) : 0;
	p->child_count = n;
	p->children = children;
	return p;
}

static bool pdo_duckdb_variant_probe_hit(duckdb_vector vec, idx_t row, const pdo_duckdb_variant_probe *p)
{
	uint64_t *validity = duckdb_vector_get_validity(vec);
	idx_t i;

	if (validity && !duckdb_validity_row_is_valid(validity, row)) {
		return false;
	}

	switch (p->type) {
		case DUCKDB_TYPE_VARIANT:
#ifdef HAVE_DUCKDB_V2
			pdo_duckdb_tls_probe_hit_type = p->opaque_type;
#endif
			return true;

		case DUCKDB_TYPE_LIST:
		case DUCKDB_TYPE_MAP: {
			duckdb_list_entry e = ((duckdb_list_entry *)duckdb_vector_get_data(vec))[row];
			idx_t size = duckdb_list_vector_get_size(vec);
			duckdb_vector child = duckdb_list_vector_get_child(vec);

			if (e.offset > size || e.length > size - e.offset) {
				return false;
			}
			for (i = 0; i < e.length; i++) {
				if (p->type == DUCKDB_TYPE_LIST) {
					if (pdo_duckdb_variant_probe_hit(child, e.offset + i, p->children[0])) {
						return true;
					}
					continue;
				}
				if (p->children[0] && pdo_duckdb_variant_probe_hit(
						duckdb_struct_vector_get_child(child, 0), e.offset + i, p->children[0])) {
					return true;
				}
				if (p->children[1] && pdo_duckdb_variant_probe_hit(
						duckdb_struct_vector_get_child(child, 1), e.offset + i, p->children[1])) {
					return true;
				}
			}
			return false;
		}

		case DUCKDB_TYPE_ARRAY: {
			duckdb_vector child = duckdb_array_vector_get_child(vec);
			idx_t n = p->array_size;

			if (n && row > (idx_t)-1 / n) {
				return false;
			}
			for (i = 0; i < n; i++) {
				if (pdo_duckdb_variant_probe_hit(child, row * n + i, p->children[0])) {
					return true;
				}
			}
			return false;
		}

		case DUCKDB_TYPE_STRUCT:
			for (i = 0; i < p->child_count; i++) {
				if (p->children[i] && pdo_duckdb_variant_probe_hit(
						duckdb_struct_vector_get_child(vec, i), row, p->children[i])) {
					return true;
				}
			}
			return false;

		case DUCKDB_TYPE_UNION: {
			idx_t tag = (idx_t)((uint8_t *)duckdb_vector_get_data(
				duckdb_struct_vector_get_child(vec, 0)))[row];

			return tag < p->child_count && p->children[tag]
				&& pdo_duckdb_variant_probe_hit(
					duckdb_struct_vector_get_child(vec, tag + 1), row, p->children[tag]);
		}

		default:
			return false;
	}
}

static bool pdo_duckdb_stmt_row_has_variant(pdo_duckdb_stmt *S)
{
	pdo_duckdb_chunk_cache *cc = &pdo_duckdb_tls_chunk_cache;
	idx_t i;

	for (i = 0; i < S->variant_col_count; i++) {
		idx_t col = S->variant_cols[i];
		duckdb_vector vec = cc->chunk == S->chunk && col < cc->ncols
			? cc->vecs[col] : duckdb_data_chunk_get_vector(S->chunk, col);

		if (vec && pdo_duckdb_variant_probe_hit(vec, S->cur, S->col_variant_probes[col])) {
			return true;
		}
	}
	return false;
}
/* }}} */

static void pdo_duckdb_stmt_alloc_converted_row(pdo_duckdb_stmt *S)
{
	if (!S->row_canonical) {
		S->row_canonical = ecalloc(S->col_count, sizeof(zval));
		S->row_values = ecalloc(S->col_count, sizeof(zval));
		S->row_value_count = S->col_count;
	}
}

static void pdo_duckdb_stmt_clear_converted_row(pdo_duckdb_stmt *S, bool release)
{
	S->row_native = false;
	if (!S->row_values && !S->row_canonical) { return; }
	/* Releasing shared array payloads can collect unrelated user destructors. */
	bool gc_was_enabled = gc_enable(false);
	zend_try {
		for (idx_t c = 0; c < S->row_value_count; c++) {
			zval value;
			if (S->row_values && !Z_ISUNDEF(S->row_values[c])) {
				ZVAL_COPY_VALUE(&value, &S->row_values[c]);
				ZVAL_UNDEF(&S->row_values[c]);
				zval_ptr_dtor(&value);
			}
			if (S->row_canonical && !Z_ISUNDEF(S->row_canonical[c])) {
				ZVAL_COPY_VALUE(&value, &S->row_canonical[c]);
				ZVAL_UNDEF(&S->row_canonical[c]);
				zval_ptr_dtor(&value);
			}
		}
		if (release) {
			if (S->row_values) { efree(S->row_values); S->row_values = NULL; }
			if (S->row_canonical) { efree(S->row_canonical); S->row_canonical = NULL; }
			S->row_value_count = 0;
		}
	} zend_catch {
		gc_enable(gc_was_enabled);
		zend_bailout();
	} zend_end_try();
	gc_enable(gc_was_enabled);
}

static void pdo_duckdb_stmt_reset_result(pdo_duckdb_stmt *S)
{
	for (size_t i = 0; i < sizeof(S->scalar_text_cache) / sizeof(S->scalar_text_cache[0]); i++) {
		if (S->scalar_text_cache[i]) {
			zend_string_release(S->scalar_text_cache[i]);
			S->scalar_text_cache[i] = NULL;
		}
	}
	pdo_duckdb_stmt_clear_converted_row(S, true);
	S->has_canonical_cols = false;
	S->has_varchar_cols = false;
	S->has_timestamp_cols = false;
	S->chunk_has_extreme_timestamp = false;
	if (S->col_native_classes) {
		efree(S->col_native_classes);
		S->col_native_classes = NULL;
	}
	if (S->col_native_types) {
		for (idx_t c = 0; c < S->col_count; c++) {
			if (S->col_native_types[c]) {
				zend_string_release(S->col_native_types[c]);
			}
		}
		efree(S->col_native_types);
		S->col_native_types = NULL;
	}
	if (S->variant_cols) {
		efree(S->variant_cols);
		S->variant_cols = NULL;
	}
	S->variant_col_count = 0;
	if (S->col_variant_probes) {
		idx_t c;
		for (c = 0; c < S->col_count; c++) {
			pdo_duckdb_variant_probe_destroy(S->col_variant_probes[c]);
		}
		efree(S->col_variant_probes);
		S->col_variant_probes = NULL;
	}
	if (S->col_nested_renderers) {
		idx_t c;
		for (c = 0; c < S->col_count; c++) {
			pdo_duckdb_nested_render_type_destroy(S->col_nested_renderers[c]);
		}
		efree(S->col_nested_renderers);
		S->col_nested_renderers = NULL;
	}
	if (S->col_logical_types) {
		idx_t c;
		for (c = 0; c < S->col_count; c++) {
			duckdb_destroy_logical_type(&S->col_logical_types[c]);
		}
		efree(S->col_logical_types);
		S->col_logical_types = NULL;
	}
	if (S->col_types) {
		efree(S->col_types);
		S->col_types = NULL;
	}
	S->col_count = 0;
	pdo_duckdb_col_aux_release(S);

	if (S->chunk) {
		pdo_duckdb_chunk_cache_invalidate(S->chunk);
		duckdb_destroy_data_chunk(&S->chunk);
		S->chunk = NULL;
	}
	if (S->has_result) {
		pdo_duckdb_native_cleanup_enter(S->H);
		if (S->bridge_result) {
			pdd_bridge_result_destroy(&S->bridge_result);
		} else {
			duckdb_destroy_result(&S->result);
		}
		pdo_duckdb_instance_unlock(S->H);
		S->has_result = false;
	}
	S->chunk_size = 0;
	S->cur = 0;
	S->started = false;
	S->done = false;
}

static void pdo_duckdb_stmt_reset_result_full(pdo_stmt_t *stmt)
{
	pdo_duckdb_stmt_reset_result((pdo_duckdb_stmt *)stmt->driver_data);
	php_pdo_stmt_set_column_count(stmt, 0);
}

static zend_long pdo_duckdb_stmt_rows_changed(duckdb_result *result)
{
	return duckdb_result_return_type(*result) == DUCKDB_RESULT_TYPE_CHANGED_ROWS
		? (zend_long)duckdb_rows_changed(result)
		: 0;
}

static int pdo_duckdb_stmt_bridge_error(pdo_stmt_t *stmt, pdd_bridge_error *error,
		unsigned int code)
{
	zend_try {
		pdo_duckdb_error_stmt_code(stmt, code,
			error->data ? error->data : "DuckDB query bridge failed");
	} zend_catch {
		pdd_bridge_error_free(error);
		zend_bailout();
	} zend_end_try();
	pdd_bridge_error_free(error);
	return 0;
}

static bool pdo_duckdb_type_needs_canonical_row(duckdb_type type)
{
	switch (type) {
		case DUCKDB_TYPE_LIST:
		case DUCKDB_TYPE_ARRAY:
		case DUCKDB_TYPE_STRUCT:
		case DUCKDB_TYPE_MAP:
		case DUCKDB_TYPE_UNION:
		case DUCKDB_TYPE_VARIANT:
		case DUCKDB_TYPE_ENUM:
			return true;
		default:
			return false;
	}
}

static bool pdo_duckdb_stmt_cache_columns(pdo_stmt_t *stmt)
{
	pdo_duckdb_stmt *S = (pdo_duckdb_stmt *)stmt->driver_data;
	idx_t c, n, flagged = 0;
	pdd_bridge_error error = {0};

	if (S->bridge_result) {
		idx_t rows_changed;
		bool streaming;
		if (pdd_bridge_result_info(S->bridge_result, &n, &rows_changed, &streaming, &error) != PDD_BRIDGE_OK) {
			pdo_duckdb_stmt_bridge_error(stmt, &error, PDO_DUCKDB_ERRCODE_GENERAL);
			return false;
		}
	} else {
		n = duckdb_column_count(&S->result);
	}
	if (n == 0) {
		return true;
	}

	/* A memory_limit bailout can unwind from any allocation below into
	 * reset_result, so col_count only ever covers fully published columns. */
	S->col_types = safe_emalloc(n, sizeof(duckdb_type), 0);
	S->col_logical_types = safe_emalloc(n, sizeof(duckdb_logical_type), 0);
	S->col_nested_renderers = ecalloc(n, sizeof(pdo_duckdb_nested_render_type *));
	S->col_variant_probes = ecalloc(n, sizeof(pdo_duckdb_variant_probe *));
	for (c = 0; c < n; c++) {
		if (S->bridge_result) {
			pdd_bridge_bytes name = {0};
			if (pdd_bridge_result_column(S->bridge_result, c, &name, &S->col_logical_types[c], &error) != PDD_BRIDGE_OK) {
				pdo_duckdb_stmt_bridge_error(stmt, &error, PDO_DUCKDB_ERRCODE_GENERAL);
				return false;
			}
			pdd_bridge_bytes_free(&name);
			S->col_types[c] = duckdb_get_type_id(S->col_logical_types[c]);
		} else {
			S->col_types[c] = duckdb_column_type(&S->result, c);
			S->col_logical_types[c] = duckdb_column_logical_type(&S->result, c);
		}
		S->col_count = c + 1;
		S->has_canonical_cols |= pdo_duckdb_type_needs_canonical_row(S->col_types[c]);
		S->has_varchar_cols |= S->col_types[c] == DUCKDB_TYPE_VARCHAR;
		S->has_timestamp_cols |= S->col_types[c] == DUCKDB_TYPE_TIMESTAMP
			|| S->col_types[c] == DUCKDB_TYPE_TIMESTAMP_TZ
			|| S->col_types[c] == DUCKDB_TYPE_TIMESTAMP_S
			|| S->col_types[c] == DUCKDB_TYPE_TIMESTAMP_MS;
		S->col_variant_probes[c] = pdo_duckdb_variant_probe_build(S->col_logical_types[c]);
		if (S->col_variant_probes[c]) {
			flagged++;
		}
		switch (S->col_types[c]) {
			case DUCKDB_TYPE_LIST:
			case DUCKDB_TYPE_ARRAY:
			case DUCKDB_TYPE_STRUCT:
			case DUCKDB_TYPE_MAP:
			case DUCKDB_TYPE_UNION:
				S->col_nested_renderers[c] = pdo_duckdb_nested_render_type_build(
					S->col_types[c], S->col_logical_types[c], false);
				break;
			default:
				break;
		}
	}
	if (flagged) {
		S->variant_cols = safe_emalloc(flagged, sizeof(idx_t), 0);
		for (c = 0; c < n; c++) {
			if (S->col_variant_probes[c]) {
				S->variant_cols[S->variant_col_count++] = c;
			}
		}
	}
	pdo_duckdb_stmt_cache_col_aux(S);
	return true;
}

static void pdo_duckdb_stmt_clear_expanded_bindings(pdo_duckdb_stmt *S)
{
	if (!S->expanded_bindings) {
		return;
	}
	for (size_t i = 0; i < S->expanded_binding_count; i++) {
		if (S->expanded_bindings[i].value) {
			zend_string_release(S->expanded_bindings[i].value);
			S->expanded_bindings[i].value = NULL;
		}
	}
}

void pdo_duckdb_stmt_link(pdo_duckdb_stmt *S, pdo_duckdb_db_handle *H)
{
	S->H = H;
	if (H->persistent) {
		return;
	}
	S->next_live = H->statements;
	if (H->statements) {
		H->statements->prev_live = S;
	}
	H->statements = S;
}

static void pdo_duckdb_stmt_unlink(pdo_duckdb_stmt *S)
{
	if (!S->H || S->H->persistent) {
		return;
	}
	if (S->prev_live) {
		S->prev_live->next_live = S->next_live;
	} else {
		S->H->statements = S->next_live;
	}
	if (S->next_live) {
		S->next_live->prev_live = S->prev_live;
	}
	S->prev_live = NULL;
	S->next_live = NULL;
	S->H = NULL;
}

/* Runs from the statement's destructor, or from the driver's closer when GC or
 * request shutdown frees the PDO object first; a statement released by the
 * closer has no native state left. */
static void pdo_duckdb_stmt_release_native(pdo_duckdb_stmt *S)
{
	pdo_duckdb_stmt_reset_result(S);
	if (S->prepared) {
		pdo_duckdb_native_cleanup_enter(S->H);
		duckdb_destroy_prepare(&S->prepared);
		pdo_duckdb_instance_unlock(S->H);
		S->prepared = NULL;
	}
	pdo_duckdb_stmt_unlink(S);
}

void pdo_duckdb_statements_release(pdo_duckdb_db_handle *H)
{
	while (H->statements) {
		pdo_duckdb_stmt_release_native(H->statements);
	}
}

static int pdo_duckdb_stmt_dtor(pdo_stmt_t *stmt)
{
	pdo_duckdb_stmt *S = (pdo_duckdb_stmt *)stmt->driver_data;

	pdo_duckdb_stmt_release_native(S);
	pdo_duckdb_stmt_clear_expanded_bindings(S);
	if (S->expanded_bindings) {
		efree(S->expanded_bindings);
	}
	pdo_duckdb_sql_plan_destroy(S->sql_plan);
	pdo_duckdb_clear_einfo(&S->einfo, false);
	efree(S);
	return 1;
}

/* The caller holds the instance lock; a PHP allocation bailout must release
 * the native result and that lock before request shutdown destroys the PDO. */
static zend_string *pdo_duckdb_stmt_copy_error_locked(pdo_duckdb_stmt *S,
		duckdb_pending_result *pending, const char *message)
{
	zend_string *error = NULL;

	zend_try {
		error = zend_string_init(message, strlen(message), 0);
	} zend_catch {
		if (pending) {
			duckdb_destroy_pending(pending);
		}
		duckdb_destroy_result(&S->result);
		S->has_result = false;
		pdo_duckdb_instance_unlock(S->H);
		zend_bailout();
	} zend_end_try();
	return error;
}

static int pdo_duckdb_stmt_execute(pdo_stmt_t *stmt)
{
	pdo_duckdb_stmt *S = (pdo_duckdb_stmt *)stmt->driver_data;
	duckdb_pending_result pending = NULL;
	duckdb_state execute_state;
	unsigned int error_code = S->H->unbuffered
		? PDO_DUCKDB_ERRCODE_STREAMING : PDO_DUCKDB_ERRCODE_GENERAL;
	const char *native_error = NULL;
	zend_string *error = NULL, *expanded = NULL;
	pdd_bridge_error bridge_error = {0};
	pdd_bridge_status status;
	bool remote = false, attached = false;

	pdo_duckdb_stmt_reset_result_full(stmt);
	stmt->row_count = 0;
	if (!S->binds_cleared) {
		pdo_duckdb_stmt_clear_expanded_bindings(S);
		if (S->prepared) {
			pdo_duckdb_instance_lock(S->H);
			duckdb_clear_bindings(S->prepared);
			pdo_duckdb_instance_unlock(S->H);
		}
	}
	S->binds_cleared = false;

	if (!pdo_duckdb_native_enter(S->H)) {
		pdo_duckdb_error_stmt_code(stmt, PDO_DUCKDB_ERRCODE_SANDBOX, pdo_duckdb_sandbox_error(S->H));
		return 0;
	}
	status = pdd_bridge_connection_is_remote(S->H->conn, &remote, &bridge_error);
	if (status == PDD_BRIDGE_OK) {
		status = pdd_bridge_connection_has_remote_catalogs(S->H->conn, &attached, &bridge_error);
	}
	pdo_duckdb_instance_unlock(S->H);
	if (status != PDD_BRIDGE_OK) {
		return pdo_duckdb_stmt_bridge_error(stmt, &bridge_error, error_code);
	}
	S->deferred_query = S->deferred_query || remote || attached;
	if (S->deferred_query) {
		expanded = pdo_duckdb_sql_expand(S->sql_plan, S->expanded_bindings,
			S->expanded_binding_count, &error);
		if (!expanded) {
			pdo_duckdb_stmt_clear_expanded_bindings(S);
			if (PDO_DUCKDB_HAS_OOM()) {
				if (error) zend_string_release(error);
				return 0;
			}
			pdo_duckdb_error_stmt(stmt, ZSTR_VAL(error));
			zend_string_release(error);
			return 0;
		}
	}
	pdo_duckdb_stmt_clear_expanded_bindings(S);
	if (!(S->deferred_query || !S->prepared
			|| duckdb_prepared_statement_type(S->prepared) != DUCKDB_STATEMENT_TYPE_SELECT
			? pdo_duckdb_native_enter_write(S->H) : pdo_duckdb_native_enter(S->H))) {
		if (expanded) {
			zend_string_release(expanded);
		}
		pdo_duckdb_error_stmt_code(stmt, PDO_DUCKDB_ERRCODE_SANDBOX, pdo_duckdb_sandbox_error(S->H));
		return 0;
	}

	if (S->deferred_query) {
		idx_t columns, rows_changed;
		bool streaming;

		status = pdd_bridge_query_execute(S->H->conn, ZSTR_VAL(expanded), ZSTR_LEN(expanded),
			S->H->unbuffered, &S->bridge_result, &bridge_error);
		S->has_result = S->bridge_result != NULL;
		if (status == PDD_BRIDGE_OK) {
			status = pdd_bridge_result_info(S->bridge_result, &columns, &rows_changed,
				&streaming, &bridge_error);
		}
		if (status != PDD_BRIDGE_OK) {
			pdo_duckdb_sync_failed_transaction(stmt->dbh);
		}
		pdo_duckdb_instance_unlock(S->H);
		zend_string_release(expanded);
		if (status != PDD_BRIDGE_OK) {
			pdo_duckdb_stmt_reset_result_full(stmt);
			return pdo_duckdb_stmt_bridge_error(stmt, &bridge_error, error_code);
		}
		stmt->row_count = (zend_long)rows_changed;
	} else {
		pdd_bridge_prepared_type_insert_values(S->H->conn, S->prepared);
		if (S->H->unbuffered) {
			execute_state = duckdb_pending_prepared_streaming(S->prepared, &pending);
			if (execute_state != DuckDBSuccess) {
				native_error = pending ? duckdb_pending_error(pending) : "Unable to create streaming result";
			} else {
				execute_state = duckdb_execute_pending(pending, &S->result);
				if (execute_state != DuckDBSuccess) {
					native_error = duckdb_result_error(&S->result);
				}
			}
		} else {
			execute_state = duckdb_execute_prepared(S->prepared, &S->result);
			if (execute_state != DuckDBSuccess) {
				native_error = duckdb_result_error(&S->result);
			}
		}
		if (execute_state != DuckDBSuccess) {
			const char *message = native_error ? native_error : "Unable to execute DuckDB statement";
			error = pdo_duckdb_stmt_copy_error_locked(S, &pending, message);
			duckdb_destroy_pending(&pending);
			duckdb_destroy_result(&S->result);
			pdo_duckdb_sync_failed_transaction(stmt->dbh);
			pdo_duckdb_instance_unlock(S->H);
			pdo_duckdb_error_stmt_code(stmt, error_code, ZSTR_VAL(error));
			zend_string_release(error);
			return 0;
		}
		duckdb_destroy_pending(&pending);
		S->has_result = true;
		stmt->row_count = pdo_duckdb_stmt_rows_changed(&S->result);
		pdo_duckdb_instance_unlock(S->H);
	}
	if (UNEXPECTED(S->transaction_effect != PDO_DUCKDB_TRANSACTION_NONE)) {
		pdo_duckdb_apply_transaction_effect(stmt->dbh, S->transaction_effect);
	}
	if (!pdo_duckdb_stmt_cache_columns(stmt)) {
		pdo_duckdb_stmt_reset_result_full(stmt);
		stmt->row_count = 0;
		return 0;
	}
	php_pdo_stmt_set_column_count(stmt, (int)S->col_count);
	/* PDO only auto-describes when !stmt->executed, including after re-execute. */
	if (S->col_count > 0) {
		stmt->executed = 0;
	}
	pdo_duckdb_clear_einfo(&S->einfo, false);
	return 1;
}

/* {{{ value reconstruction
 *
 * The legacy duckdb_value_* row API returns NULL for newer and nested types,
 * and the data-chunk API has no per-cell stringifier. Rebuilding a duckdb_value
 * from the vector and passing it to duckdb_get_varchar() renders any type,
 * nested ones included, to canonical text. Native scalars skip this path. */

static duckdb_value pdo_duckdb_cell_to_value_typed(duckdb_vector vec, idx_t row,
	duckdb_logical_type lt, bool destroy_lt, bool *unsupported_variant);

static duckdb_value pdo_duckdb_enum_value(duckdb_logical_type lt, void *data, idx_t row)
{
	uint64_t idx;
	switch (duckdb_enum_internal_type(lt)) {
		case DUCKDB_TYPE_USMALLINT: idx = ((uint16_t *)data)[row]; break;
		case DUCKDB_TYPE_UINTEGER:  idx = ((uint32_t *)data)[row]; break;
		case DUCKDB_TYPE_UTINYINT:
		default:                    idx = ((uint8_t *)data)[row];  break;
	}
	if (idx >= duckdb_enum_dictionary_size(lt)) {
		return duckdb_create_null_value();
	}
	return duckdb_create_enum_value(lt, idx);
}

static const char pdo_duckdb_digit_pairs[] =
	"0001020304050607080910111213141516171819"
	"2021222324252627282930313233343536373839"
	"4041424344454647484950515253545556575859"
	"6061626364656667686970717273747576777879"
	"8081828384858687888990919293949596979899";

static size_t pdo_duckdb_format_u64(uint64_t value, char *out)
{
	char tmp[20];
	size_t pos = sizeof(tmp);

	/* Write inner pairs with their leading zero, but not the first digit. */
	while (value >= 100) {
		uint64_t quotient = value / 100;
		pos -= 2;
		memcpy(tmp + pos, pdo_duckdb_digit_pairs + 2 * (value - quotient * 100), 2);
		value = quotient;
	}
	if (value >= 10) {
		pos -= 2;
		memcpy(tmp + pos, pdo_duckdb_digit_pairs + 2 * value, 2);
	} else {
		tmp[--pos] = (char)('0' + value);
	}

	memcpy(out, tmp + pos, sizeof(tmp) - pos);
	return sizeof(tmp) - pos;
}

static size_t pdo_duckdb_format_u128(uint64_t upper, uint64_t lower, char *out)
{
	char tmp[40];
	size_t pos = sizeof(tmp);

	if (upper == 0) {
		return pdo_duckdb_format_u64(lower, out);
	}

	/* Divide out nine decimal digits at once. Inner groups retain their
	 * zero padding; the leading group uses only its significant digits. */
	const uint32_t radix = 1000000000;
	bool more;
#if PDO_DUCKDB_HAVE_INT128
	__uint128_t value = ((__uint128_t)upper << 64) | lower;
#else
	uint32_t limbs[4] = {(uint32_t)(upper >> 32), (uint32_t)upper,
		(uint32_t)(lower >> 32), (uint32_t)lower};
#endif

	do {
		uint32_t digits;
#if PDO_DUCKDB_HAVE_INT128
		digits = (uint32_t)(value % radix);
		value /= radix;
		more = value != 0;
#else
		/* rem < radix, so combining it with a 32-bit limb fits in u64. */
		uint64_t rem = 0;
		uint32_t nonzero = 0;
		for (unsigned i = 0; i < 4; i++) {
			uint64_t cur = (rem << 32) | limbs[i];
			limbs[i] = (uint32_t)(cur / radix);
			rem = cur % radix;
			nonzero |= limbs[i];
		}
		digits = (uint32_t)rem;
		more = nonzero != 0;
#endif
		if (more) {
			/* Write all nine digits in an inner group, even when it starts with zero. */
			for (unsigned i = 0; i < 4; i++) {
				uint32_t quotient = digits / 100;
				pos -= 2;
				memcpy(tmp + pos, pdo_duckdb_digit_pairs + 2 * (digits - quotient * 100), 2);
				digits = quotient;
			}
			tmp[--pos] = (char)('0' + digits);
		} else {
			char leading[20];
			size_t len = pdo_duckdb_format_u64(digits, leading);
			pos -= len;
			memcpy(tmp + pos, leading, len);
		}
	} while (more);

	memcpy(out, tmp + pos, sizeof(tmp) - pos);
	return sizeof(tmp) - pos;
}

static zend_string *pdo_duckdb_uhugeint_to_string(duckdb_uhugeint h)
{
	char digits[40];
	size_t len = pdo_duckdb_format_u128(h.upper, h.lower, digits);
	return zend_string_init(digits, len, 0);
}

/* Convert a signed two-limb value to magnitude digits without negating
 * a signed minimum or losing the carry when the lower limb is zero. */
static zend_always_inline size_t pdo_duckdb_format_hugeint_magnitude(duckdb_hugeint h, char *digits)
{
	uint64_t upper = (uint64_t)h.upper;
	uint64_t lower = h.lower;

	if (h.upper < 0) {
		lower = ~lower + 1;
		upper = ~upper + (lower == 0 ? 1 : 0);
	}

	return upper == 0 ? pdo_duckdb_format_u64(lower, digits)
		: pdo_duckdb_format_u128(upper, lower, digits);
}

static zend_string *pdo_duckdb_hugeint_to_string(duckdb_hugeint h)
{
	char digits[40], out[41];
	size_t len = pdo_duckdb_format_hugeint_magnitude(h, digits);

	if (h.upper < 0) {
		out[0] = '-';
		memcpy(out + 1, digits, len);
		return zend_string_init(out, len + 1, 0);
	}

	return zend_string_init(digits, len, 0);
}

static bool pdo_duckdb_decimal_meta_ok(uint8_t width, uint8_t scale)
{
	/* DuckDB Decimal::IsValidWidthScale: width in [1,38], scale <= width.
	 * Deserialization and Parquet only enforce width <= 38, so a hostile
	 * scale can be any uint8. The fast renderer writes 2+scale bytes into
	 * a 43-byte stack buffer. */
	return width >= 1 && width <= 38 && scale <= width;
}

static bool pdo_duckdb_enum_label(duckdb_logical_type type, idx_t index,
		pdd_bridge_bytes *bytes)
{
	duckdb_value scalar = duckdb_create_enum_value(type, index);
	pdd_bridge_value *value = NULL;
	pdd_bridge_error error = {0};
	bool is_null = false;
	bool ok = scalar && pdd_bridge_value_from_c(scalar, &value, &error) == PDD_BRIDGE_OK
		&& pdd_bridge_value_render(value, NULL, bytes, &is_null, &error) == PDD_BRIDGE_OK
		&& !is_null;

	pdd_bridge_value_destroy(&value);
	if (scalar) { duckdb_destroy_value(&scalar); }
	pdd_bridge_error_free(&error);
	return ok;
}

/* Invalid metadata or allocation failure leaves the column unflagged so the
 * generic renderer handles it. */
static void pdo_duckdb_stmt_cache_col_aux(pdo_duckdb_stmt *S)
{
	pdo_duckdb_col_aux_cache *a = &pdo_duckdb_tls_col_aux;
	idx_t c;

	/* The evicted statement falls back to the generic logical-type path. */
	pdo_duckdb_col_aux_free_content();
	a->owner = NULL;
	a->ncols = 0;
	if (S->col_count == 0) {
		return;
	}
	if (S->col_count > a->cap) {
		pdo_duckdb_col_aux *cols = realloc(a->cols, sizeof(*cols) * (size_t)S->col_count);

		if (!cols) {
			return;
		}
		a->cols = cols;
		a->cap = S->col_count;
	}
	memset(a->cols, 0, sizeof(*a->cols) * (size_t)S->col_count);
	for (c = 0; c < S->col_count; c++) {
		duckdb_type tid = S->col_types[c];
		duckdb_logical_type lt = S->col_logical_types[c];

		if (tid == DUCKDB_TYPE_DECIMAL) {
			uint8_t width = duckdb_decimal_width(lt);
			uint8_t scale = duckdb_decimal_scale(lt);
			duckdb_type internal = duckdb_decimal_internal_type(lt);

			if (pdo_duckdb_decimal_meta_ok(width, scale)
					&& (internal == DUCKDB_TYPE_SMALLINT || internal == DUCKDB_TYPE_INTEGER
						|| internal == DUCKDB_TYPE_BIGINT || internal == DUCKDB_TYPE_HUGEINT)) {
				a->cols[c].is_decimal = true;
				a->cols[c].dec_width = width;
				a->cols[c].dec_scale = scale;
				a->cols[c].dec_internal = internal;
			}
		} else if (tid == DUCKDB_TYPE_ENUM) {
			duckdb_type internal = duckdb_enum_internal_type(lt);

			if (internal == DUCKDB_TYPE_UTINYINT || internal == DUCKDB_TYPE_USMALLINT
					|| internal == DUCKDB_TYPE_UINTEGER) {
				uint64_t n = duckdb_enum_dictionary_size(lt);
				uint64_t i, j;
				char **vals;
				size_t *lens;
				bool ok = true;

				if (n > (uint64_t)SIZE_MAX / sizeof(*vals)
						|| n > (uint64_t)SIZE_MAX / sizeof(*lens)) {
					continue;
				}
				vals = n ? malloc(sizeof(*vals) * (size_t)n) : NULL;
				lens = n ? malloc(sizeof(*lens) * (size_t)n) : NULL;
				if (n && (!vals || !lens)) {
					free(vals);
					free(lens);
					continue;
				}
				for (i = 0; i < n; i++) {
					pdd_bridge_bytes label = {0};

					if (!pdo_duckdb_enum_label(lt, i, &label) || label.length == SIZE_MAX) {
						pdd_bridge_bytes_free(&label);
						ok = false;
						break;
					}
					vals[i] = malloc(label.length + 1);
					if (!vals[i]) {
						pdd_bridge_bytes_free(&label);
						ok = false;
						break;
					}
					memcpy(vals[i], label.data, label.length);
					vals[i][label.length] = '\0';
					lens[i] = label.length;
					pdd_bridge_bytes_free(&label);
				}
				if (!ok) {
					for (j = 0; j < i; j++) {
						free(vals[j]);
					}
					free(vals);
					free(lens);
					continue;
				}
				a->cols[c].is_enum = true;
				a->cols[c].enum_internal = internal;
				a->cols[c].enum_vals = vals;
				a->cols[c].enum_lens = lens;
				a->cols[c].enum_size = n;
			}
		}
	}
	a->owner = S;
	a->ncols = S->col_count;
}

static bool pdo_duckdb_decimal_from_vector(duckdb_logical_type lt, void *data, idx_t row, duckdb_decimal *d)
{
	d->width = duckdb_decimal_width(lt);
	d->scale = duckdb_decimal_scale(lt);
	if (!pdo_duckdb_decimal_meta_ok(d->width, d->scale)) {
		return false;
	}

	switch (duckdb_decimal_internal_type(lt)) {
		case DUCKDB_TYPE_SMALLINT: {
			int64_t v = ((int16_t *)data)[row];
			d->value.lower = (uint64_t)v;
			d->value.upper = v < 0 ? -1 : 0;
			return true;
		}
		case DUCKDB_TYPE_INTEGER: {
			int64_t v = ((int32_t *)data)[row];
			d->value.lower = (uint64_t)v;
			d->value.upper = v < 0 ? -1 : 0;
			return true;
		}
		case DUCKDB_TYPE_BIGINT: {
			int64_t v = ((int64_t *)data)[row];
			d->value.lower = (uint64_t)v;
			d->value.upper = v < 0 ? -1 : 0;
			return true;
		}
		case DUCKDB_TYPE_HUGEINT:
			d->value = ((duckdb_hugeint *)data)[row];
			return true;
		default:
			/* Unknown internal width, only reachable from a corrupt storage
			 * file. A 16-byte HUGEINT read could overrun a narrower vector. */
			return false;
	}
}

static duckdb_value pdo_duckdb_decimal_value(duckdb_logical_type lt, void *data, idx_t row)
{
	duckdb_decimal d;

	if (!pdo_duckdb_decimal_from_vector(lt, data, row, &d)) {
		return duckdb_create_null_value();
	}
	return duckdb_create_decimal(d);
}

/* Up to 39 magnitude digits, a sign, decimal point and leading zero. */
#define PDO_DUCKDB_DECIMAL_TEXT_CAP 43

static zend_always_inline size_t pdo_duckdb_write_decimal_digits(char *out, const char *digits, size_t len,
		bool neg, uint8_t width, uint8_t scale)
{
	size_t pos = 0, int_len;

	if (neg) {
		out[pos++] = '-';
	}

	if (scale == 0) {
		memcpy(out + pos, digits, len);
		return pos + len;
	}

	if (len <= scale) {
		size_t zeros = (size_t)scale - len;
		/* DuckDB writes the integer-part '0' only when the type has room for an
		 * integer digit: DECIMAL(4,2) renders 0.05, DECIMAL(2,2) renders .05. */
		if (width > scale) {
			out[pos++] = '0';
		}
		if (pos + 1 + zeros + len > PDO_DUCKDB_DECIMAL_TEXT_CAP) {
			return 0;
		}
		out[pos++] = '.';
		memset(out + pos, '0', zeros);
		pos += zeros;
		memcpy(out + pos, digits, len);
		return pos + len;
	}

	int_len = len - scale;
	memcpy(out + pos, digits, int_len);
	pos += int_len;
	out[pos++] = '.';
	memcpy(out + pos, digits + int_len, scale);
	return pos + scale;
}

static zend_string *pdo_duckdb_decimal_digits_to_string(const char *digits, size_t len, bool neg, uint8_t width, uint8_t scale)
{
	char out[PDO_DUCKDB_DECIMAL_TEXT_CAP];
	size_t written = pdo_duckdb_write_decimal_digits(out, digits, len, neg, width, scale);

	return zend_string_init(out, written, 0);
}

static size_t pdo_duckdb_write_wide_decimal(char *out, duckdb_decimal d)
{
	char digits[40];
	size_t len;

	ZEND_ASSERT(pdo_duckdb_decimal_meta_ok(d.width, d.scale));
	len = pdo_duckdb_format_hugeint_magnitude(d.value, digits);
	return pdo_duckdb_write_decimal_digits(out, digits, len, d.value.upper < 0, d.width, d.scale);
}

static zend_string *pdo_duckdb_decimal_to_string(duckdb_decimal d)
{
	char out[PDO_DUCKDB_DECIMAL_TEXT_CAP];
	size_t len = pdo_duckdb_write_wide_decimal(out, d);

	return zend_string_init(out, len, 0);
}

static size_t pdo_duckdb_append_fraction(char *buf, size_t len, int64_t fraction, int width)
{
	char frac[10];
	int keep = width;

	if (fraction == 0) {
		return len;
	}

	/* DuckDB stores microsecond and nanosecond fractions as non-negative
	 * values within the respective precision. Keep the formatter fallback. */
	if ((uint64_t)fraction < (width == 6 ? 1000000U : 1000000000U)) {
		uint32_t digits = (uint32_t)fraction;
		char *out = buf + len;

		*out++ = '.';
		char *micros = out;
		if (width == 9) {
			uint32_t leading = digits / 1000000U;
			out[0] = '0' + leading / 100U;
			pdo_duckdb_write_two_digits(out + 1, leading % 100U);
			digits %= 1000000U;
			micros += 3;
		}
		pdo_duckdb_write_two_digits(micros, digits / 10000U);
		pdo_duckdb_write_two_digits(micros + 2, digits / 100U % 100U);
		pdo_duckdb_write_two_digits(micros + 4, digits % 100U);
		while (out[keep - 1] == '0') {
			keep--;
		}
		return len + 1 + (size_t)keep;
	}

	snprintf(frac, sizeof(frac), "%0*" PRId64, width, fraction);
	while (keep > 0 && frac[keep - 1] == '0') {
		keep--;
	}
	buf[len++] = '.';
	memcpy(buf + len, frac, (size_t)keep);
	return len + (size_t)keep;
}

static bool pdo_duckdb_format_date_part(duckdb_date date, char *buf, size_t *len)
{
	duckdb_date_struct ds;
	int n;

	if (!duckdb_is_finite_date(date)) {
		return false;
	}

	ds = duckdb_from_date(date);
	if (ds.year <= 0) {
		return false;
	}

	/* Four-digit years use the same fixed-width writer as clock fields.
	 * Keep the minimum-width format for years that need more digits. */
	if (ds.year < 10000) {
		pdo_duckdb_write_two_digits(buf, (unsigned int)ds.year / 100);
		pdo_duckdb_write_two_digits(buf + 2, (unsigned int)ds.year % 100);
		buf[4] = '-';
		pdo_duckdb_write_two_digits(buf + 5, (unsigned int)ds.month);
		buf[7] = '-';
		pdo_duckdb_write_two_digits(buf + 8, (unsigned int)ds.day);
		*len = 10;
		return true;
	}

	n = snprintf(buf, 32, "%04d-%02d-%02d", ds.year, ds.month, ds.day);
	if (n < 0 || n >= 32) {
		return false;
	}
	*len = (size_t)n;
	return true;
}

static size_t pdo_duckdb_format_time_part(duckdb_time_struct ts, char *buf)
{
	size_t len = pdo_duckdb_format_clock(buf, ts.hour, ts.min, ts.sec);
	return pdo_duckdb_append_fraction(buf, len, ts.micros, 6);
}

#define PDO_DUCKDB_NANOS_PER_DAY (INT64_C(86400) * 1000000000)

/* nanos is a time of day: 0 <= nanos < PDO_DUCKDB_NANOS_PER_DAY. */
static size_t pdo_duckdb_format_time_ns_part(int64_t nanos, char *buf)
{
	int secs = (int)(nanos / 1000000000);
	size_t len = pdo_duckdb_format_clock(buf, secs / 3600, secs / 60 % 60, secs % 60);

	return pdo_duckdb_append_fraction(buf, len, nanos % 1000000000, 9);
}

/* An int32_t offset needs at most sign + six hour digits + :MM:SS. */
static size_t pdo_duckdb_format_tz_offset(int32_t offset, char *buf)
{
	int64_t off = offset;
	unsigned int minutes, seconds;
	size_t len = 0;

	buf[len++] = off < 0 ? '-' : '+';
	if (off < 0) {
		off = -off;
	}

	if (off < 10 * 3600) {
		buf[len++] = '0';
	}
	len += pdo_duckdb_format_u64((uint64_t)off / 3600, buf + len);
	minutes = (unsigned int)(off % 3600) / 60;
	seconds = (unsigned int)(off % 60);
	if (minutes || seconds) {
		buf[len++] = ':';
		pdo_duckdb_write_two_digits(buf + len, minutes);
		len += 2;
	}
	if (seconds) {
		buf[len++] = ':';
		pdo_duckdb_write_two_digits(buf + len, seconds);
		len += 2;
	}
	return len;
}

static uint64_t pdo_duckdb_abs_i64(int64_t v)
{
	return v < 0 ? ((uint64_t) -(v + 1)) + 1 : (uint64_t)v;
}

/* Avoid 128-bit division for magnitudes that fit in 64 bits. */
static zend_string *pdo_duckdb_decimal_to_string_i64(int64_t value, uint8_t width, uint8_t scale)
{
	char digits[20];
	bool neg = value < 0;
	size_t len = pdo_duckdb_format_u64(neg ? pdo_duckdb_abs_i64(value) : (uint64_t)value, digits);

	return pdo_duckdb_decimal_digits_to_string(digits, len, neg, width, scale);
}

/* Column metadata was validated when cached. */
static bool pdo_duckdb_cached_decimal_to_zval(const pdo_duckdb_col_aux *aux, void *data, idx_t row, zval *result)
{
	switch (aux->dec_internal) {
		case DUCKDB_TYPE_SMALLINT:
			ZVAL_STR(result, pdo_duckdb_decimal_to_string_i64(
				((int16_t *)data)[row], aux->dec_width, aux->dec_scale));
			return true;
		case DUCKDB_TYPE_INTEGER:
			ZVAL_STR(result, pdo_duckdb_decimal_to_string_i64(
				((int32_t *)data)[row], aux->dec_width, aux->dec_scale));
			return true;
		case DUCKDB_TYPE_BIGINT:
			ZVAL_STR(result, pdo_duckdb_decimal_to_string_i64(
				((int64_t *)data)[row], aux->dec_width, aux->dec_scale));
			return true;
		case DUCKDB_TYPE_HUGEINT: {
			duckdb_hugeint h = ((duckdb_hugeint *)data)[row];
			char digits[40];
			size_t len = pdo_duckdb_format_hugeint_magnitude(h, digits);

			ZVAL_STR(result, pdo_duckdb_decimal_digits_to_string(
				digits, len, h.upper < 0, aux->dec_width, aux->dec_scale));
			return true;
		}
		default:
			return false;
	}
}

/* Invalid indexes fall back to the generic renderer's SQL NULL. */
static bool pdo_duckdb_cached_enum_to_zval(const pdo_duckdb_col_aux *aux, void *data, idx_t row, zval *result)
{
	uint64_t idx;

	switch (aux->enum_internal) {
		case DUCKDB_TYPE_USMALLINT: idx = ((uint16_t *)data)[row]; break;
		case DUCKDB_TYPE_UINTEGER:  idx = ((uint32_t *)data)[row]; break;
		case DUCKDB_TYPE_UTINYINT:  idx = ((uint8_t *)data)[row]; break;
		default: return false;
	}
	if (idx >= aux->enum_size) {
		return false;
	}
	ZVAL_STRINGL(result, aux->enum_vals[idx], aux->enum_lens[idx]);
	return true;
}

static size_t pdo_duckdb_format_interval_time_part(int64_t micros, char *buf)
{
	uint64_t abs_micros = pdo_duckdb_abs_i64(micros);
	uint64_t hours = abs_micros / 3600000000ULL;
	uint64_t minutes, seconds, frac;
	size_t pos = 0;

	abs_micros %= 3600000000ULL;
	minutes = abs_micros / 60000000ULL;
	abs_micros %= 60000000ULL;
	seconds = abs_micros / 1000000ULL;
	frac = abs_micros % 1000000ULL;

	if (micros < 0) {
		buf[pos++] = '-';
	}
	if (hours < 100) {
		pdo_duckdb_write_two_digits(buf + pos, (unsigned int)hours);
		pos += 2;
	} else {
		/* INTERVAL stores elapsed microseconds, not a time of day. */
		pos += pdo_duckdb_format_u64(hours, buf + pos);
	}
	buf[pos++] = ':';
	pdo_duckdb_write_two_digits(buf + pos, (unsigned int)minutes);
	pos += 2;
	buf[pos++] = ':';
	pdo_duckdb_write_two_digits(buf + pos, (unsigned int)seconds);
	pos += 2;
	return pdo_duckdb_append_fraction(buf, pos, (int64_t)frac, 6);
}

/* Nonzero calendar components use signed, singular/plural unit names.
 * Each input fits int32_t; split months into years and remaining months. */
static zend_always_inline size_t pdo_duckdb_interval_units(char *buf, size_t len,
		int32_t count, const char *unit, size_t unit_len)
{
	if (count == 0) {
		return len;
	}
	if (len) {
		buf[len++] = ' ';
	}
	if (count < 0) {
		buf[len++] = '-';
	}
	len += pdo_duckdb_format_u64(pdo_duckdb_abs_i64(count), buf + len);
	memcpy(buf + len, unit, unit_len);
	len += unit_len;
	if (count != 1 && count != -1) {
		buf[len++] = 's';
	}
	return len;
}

static bool pdo_duckdb_interval_to_string(duckdb_interval iv, zval *result)
{
	/* Signed int32 calendar units and an int64 microsecond clock fit. */
	char buf[96];
	size_t len = 0;

	if (iv.months != 0) {
		len = pdo_duckdb_interval_units(buf, len, iv.months / 12, " year", 5);
		len = pdo_duckdb_interval_units(buf, len, iv.months % 12, " month", 6);
	}
	len = pdo_duckdb_interval_units(buf, len, iv.days, " day", 4);
	if (iv.micros != 0 || len == 0) {
		size_t tlen;

		if (len) {
			buf[len++] = ' ';
		}
		tlen = pdo_duckdb_format_interval_time_part(iv.micros, buf + len);
		if (tlen == 0 || len + tlen >= sizeof(buf)) {
			return false;
		}
		len += tlen;
	}

	ZVAL_STRINGL(result, buf, len);
	return true;
}

static bool pdo_duckdb_bit_to_string(duckdb_string_t s, zval *result)
{
	static const char nibble_bits[16][5] = {
		"0000", "0001", "0010", "0011", "0100", "0101", "0110", "0111",
		"1000", "1001", "1010", "1011", "1100", "1101", "1110", "1111",
	};
	const uint8_t *raw = (const uint8_t *)duckdb_string_t_data(&s);
	idx_t size = duckdb_string_t_length(s);
	uint8_t padding;
	idx_t payload_bits, bit_count, i;
	zend_string *out;
	char *dest;

	if (size == 0) {
		return false;
	}
	padding = raw[0];
	if (padding > 7 || size - 1 > (idx_t)SIZE_MAX / 8) {
		return false;
	}
	payload_bits = (size - 1) * 8;
	if (padding > payload_bits) {
		return false;
	}
	bit_count = payload_bits - padding;

	out = zend_string_alloc((size_t)bit_count, 0);
	dest = ZSTR_VAL(out);
	i = 1;
	/* DuckDB stores all padding in the first payload byte. */
	if (padding != 0) {
		uint8_t byte = raw[i++];
		for (uint8_t bit = 8 - padding; bit != 0; bit--) {
			*dest++ = (byte & (1u << (bit - 1))) ? '1' : '0';
		}
	}
	for (; i < size; i++) {
		uint8_t byte = raw[i];
		memcpy(dest, nibble_bits[byte >> 4], 4);
		memcpy(dest + 4, nibble_bits[byte & 0x0f], 4);
		dest += 8;
	}
	*dest = '\0';
	ZVAL_STR(result, out);
	return true;
}

/* Lowercase hex for each byte value, two characters per entry. */
static const char pdo_duckdb_hex_pairs[513] =
	"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
	"202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f"
	"404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f"
	"606162636465666768696a6b6c6d6e6f707172737475767778797a7b7c7d7e7f"
	"808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f"
	"a0a1a2a3a4a5a6a7a8a9aaabacadaeafb0b1b2b3b4b5b6b7b8b9babbbcbdbebf"
	"c0c1c2c3c4c5c6c7c8c9cacbcccdcecfd0d1d2d3d4d5d6d7d8d9dadbdcdddedf"
	"e0e1e2e3e4e5e6e7e8e9eaebecedeeeff0f1f2f3f4f5f6f7f8f9fafbfcfdfeff";

/* digits is even: writes one byte of value per two characters. */
static zend_always_inline void pdo_duckdb_write_uuid_hex(char *out, uint64_t value, size_t digits)
{
	while (digits != 0) {
		const char *pair = pdo_duckdb_hex_pairs + (value & 0xff) * 2;

		out[--digits] = pair[1];
		out[--digits] = pair[0];
		value >>= 8;
	}
}

/* Writes exactly 36 bytes, without a terminator. */
static void pdo_duckdb_write_uuid(char *out, duckdb_uhugeint value)
{
	/* DuckDB flips the sign bit in the stored upper word for UUID ordering. */
	uint64_t upper = value.upper ^ (UINT64_C(1) << 63);

	pdo_duckdb_write_uuid_hex(out, upper >> 32, 8);
	out[8] = '-';
	pdo_duckdb_write_uuid_hex(out + 9, upper >> 16, 4);
	out[13] = '-';
	pdo_duckdb_write_uuid_hex(out + 14, upper, 4);
	out[18] = '-';
	pdo_duckdb_write_uuid_hex(out + 19, value.lower >> 48, 4);
	out[23] = '-';
	pdo_duckdb_write_uuid_hex(out + 24, value.lower, 12);
}

/* Midnight of 290309-12-22 (BC). DuckDB 1.5 and 2.0.0 throw from
 * duckdb_from_timestamp() and duckdb_get_varchar() on earlier values, which
 * the C API does not catch. The C++ bridge renderer does. */
#define PDO_DUCKDB_MIN_TIMESTAMP_MICROS (-INT64_C(106751991) * INT64_C(86400000000))

/* Seconds/milliseconds outside the microsecond range (including infinities)
 * retain the generic DuckDB renderer. Bound the multiply before doing it. */
static bool pdo_duckdb_scaled_timestamp(int64_t value, int64_t scale, duckdb_timestamp *out)
{
	if (value < INT64_MIN / scale || value > INT64_MAX / scale) {
		return false;
	}
	out->micros = value * scale;
	return true;
}

/* tid is one of the TIMESTAMP types and buf holds 64 bytes. Returns false for
 * infinities, years before 1 and second or millisecond values outside the
 * microsecond range. */
static bool pdo_duckdb_format_timestamp(duckdb_type tid, void *data, idx_t row, char *buf, size_t *out_len)
{
	bool utc_offset = tid == DUCKDB_TYPE_TIMESTAMP_TZ;
	bool nanoseconds = tid == DUCKDB_TYPE_TIMESTAMP_NS;
	size_t len;

#ifdef HAVE_DUCKDB_V2
	if (tid == DUCKDB_TYPE_TIMESTAMP_TZ_NS) {
		utc_offset = nanoseconds = true;
	}
#endif
	if (nanoseconds) {
		duckdb_timestamp_ns ts = ((duckdb_timestamp_ns *)data)[row];
		duckdb_date date = { (int32_t)(ts.nanos / PDO_DUCKDB_NANOS_PER_DAY) };
		int64_t nanos = ts.nanos % PDO_DUCKDB_NANOS_PER_DAY;

		if (nanos < 0) {
			date.days--;
			nanos += PDO_DUCKDB_NANOS_PER_DAY;
		}
		if (!duckdb_is_finite_timestamp_ns(ts) || !pdo_duckdb_format_date_part(date, buf, &len)) {
			return false;
		}
		buf[len++] = ' ';
		len += pdo_duckdb_format_time_ns_part(nanos, buf + len);
	} else {
		duckdb_timestamp ts;
		duckdb_timestamp_struct parts;

		if (tid == DUCKDB_TYPE_TIMESTAMP_S || tid == DUCKDB_TYPE_TIMESTAMP_MS) {
			int64_t scale = tid == DUCKDB_TYPE_TIMESTAMP_S ? INT64_C(1000000) : INT64_C(1000);
			if (!pdo_duckdb_scaled_timestamp(((int64_t *)data)[row], scale, &ts)) {
				return false;
			}
		} else {
			ts = ((duckdb_timestamp *)data)[row];
		}
		if (!duckdb_is_finite_timestamp(ts) || ts.micros < PDO_DUCKDB_MIN_TIMESTAMP_MICROS) {
			return false;
		}
		parts = duckdb_from_timestamp(ts);
		if (!pdo_duckdb_format_date_part(duckdb_to_date(parts.date), buf, &len)) {
			return false;
		}
		buf[len++] = ' ';
		len += pdo_duckdb_format_time_part(parts.time, buf + len);
	}
	if (utc_offset) {
		memcpy(buf + len, "+00", 3);
		len += 3;
	}
	*out_len = len;
	return true;
}

bool pdo_duckdb_fast_col_to_string(duckdb_type tid, duckdb_logical_type lt, void *data, idx_t row, zval *result)
{
	char buf[64];
	size_t len;

	switch (tid) {
		case DUCKDB_TYPE_UBIGINT:
			len = pdo_duckdb_format_u64(((uint64_t *)data)[row], buf);
			ZVAL_STRINGL(result, buf, len);
			return true;
		case DUCKDB_TYPE_HUGEINT:
			ZVAL_STR(result, pdo_duckdb_hugeint_to_string(((duckdb_hugeint *)data)[row]));
			return true;
		case DUCKDB_TYPE_UHUGEINT:
			ZVAL_STR(result, pdo_duckdb_uhugeint_to_string(((duckdb_uhugeint *)data)[row]));
			return true;
		case DUCKDB_TYPE_DECIMAL: {
			duckdb_decimal d;
			if (!pdo_duckdb_decimal_from_vector(lt, data, row, &d)) {
				return false;
			}
			ZVAL_STR(result, pdo_duckdb_decimal_to_string(d));
			return true;
		}
		case DUCKDB_TYPE_DATE:
			if (!pdo_duckdb_format_date_part(((duckdb_date *)data)[row], buf, &len)) {
				return false;
			}
			ZVAL_STRINGL(result, buf, len);
			return true;
		case DUCKDB_TYPE_TIME:
			len = pdo_duckdb_format_time_part(duckdb_from_time(((duckdb_time *)data)[row]), buf);
			ZVAL_STRINGL(result, buf, len);
			return true;
		case DUCKDB_TYPE_TIME_TZ: {
			duckdb_time_tz_struct ts = duckdb_from_time_tz(((duckdb_time_tz *)data)[row]);
			size_t olen;

			len = pdo_duckdb_format_time_part(ts.time, buf);
			olen = pdo_duckdb_format_tz_offset(ts.offset, buf + len);
			ZVAL_STRINGL(result, buf, len + olen);
			return true;
		}
		case DUCKDB_TYPE_TIME_NS: {
			int64_t nanos = ((int64_t *)data)[row];
			if (nanos < 0 || nanos >= PDO_DUCKDB_NANOS_PER_DAY) {
				return false;
			}
			len = pdo_duckdb_format_time_ns_part(nanos, buf);
			ZVAL_STRINGL(result, buf, len);
			return true;
		}
		case DUCKDB_TYPE_TIMESTAMP_S:
		case DUCKDB_TYPE_TIMESTAMP_MS:
		case DUCKDB_TYPE_TIMESTAMP_NS:
		case DUCKDB_TYPE_TIMESTAMP:
		case DUCKDB_TYPE_TIMESTAMP_TZ:
#ifdef HAVE_DUCKDB_V2
		case DUCKDB_TYPE_TIMESTAMP_TZ_NS:
#endif
			if (!pdo_duckdb_format_timestamp(tid, data, row, buf, &len)) {
				return false;
			}
			ZVAL_STRINGL(result, buf, len);
			return true;
		case DUCKDB_TYPE_INTERVAL:
			return pdo_duckdb_interval_to_string(((duckdb_interval *)data)[row], result);
		case DUCKDB_TYPE_UUID:
			pdo_duckdb_write_uuid(buf, ((duckdb_uhugeint *)data)[row]);
			ZVAL_STRINGL(result, buf, 36);
			return true;
		case DUCKDB_TYPE_BIT:
			return pdo_duckdb_bit_to_string(((duckdb_string_t *)data)[row], result);
		default:
			return false;
	}
}

static zend_always_inline void pdo_duckdb_smart_appendl(smart_str *out, const char *text, size_t length)
{
	if (PDO_DUCKDB_HAS_OOM()) return;
#ifdef ZEND_HAS_OOM
	smart_str_fappendl_ex(out, text, length, false, true);
#else
	smart_str_appendl(out, text, length);
#endif
}

static zend_always_inline void pdo_duckdb_smart_appendc(smart_str *out, char value)
{
	pdo_duckdb_smart_appendl(out, &value, 1);
}

static zend_always_inline void pdo_duckdb_smart_appends(smart_str *out, const char *text)
{
	pdo_duckdb_smart_appendl(out, text, strlen(text));
}

static void pdo_duckdb_smart_append_u64(smart_str *out, uint64_t value)
{
	char digits[40];
	size_t len = pdo_duckdb_format_u128(0, value, digits);
	pdo_duckdb_smart_appendl(out, digits, len);
}

static void pdo_duckdb_smart_append_i64(smart_str *out, int64_t value)
{
	if (value < 0) {
		pdo_duckdb_smart_appendc(out, '-');
		pdo_duckdb_smart_append_u64(out, pdo_duckdb_abs_i64(value));
	} else {
		pdo_duckdb_smart_append_u64(out, (uint64_t)value);
	}
}

/* Nested VARCHAR quoting mirrors DuckDB's
 * VectorCastHelpers::Calculate/WriteEscapedString<false> (the list/struct/map
 * scalar positions in function/cast/vector_cast_helpers.hpp) and
 * NestedToVarcharCast::LOOKUP_TABLE (nested_to_varchar_cast.cpp). A value is
 * single-quoted (backslash-escaping only '\'' and '\\') when empty, padded
 * with recognized whitespace, case-insensitively "null", or containing one
 * of "'(),:=[]{} (plus '\\' on 2.0). The engine applies the same test to
 * the VARCHAR rendering of every LIST/STRUCT/MAP child, so a TIME or
 * TIMESTAMP leaf (its ':') is quoted too. A UNION renders its member raw at the
 * top level; inside a container, DuckDB 2.0.1+ quotes a scalar member like any
 * other leaf (NestedToVarcharCast::WrapChildCast) while earlier engines leave
 * it raw. */
static const bool pdo_duckdb_varchar_quote_table[256] = {
	['"'] = true, ['\''] = true, ['('] = true, [')'] = true, [','] = true,
	[':'] = true, ['='] = true, ['['] = true, [']'] = true, ['{'] = true,
	['}'] = true,
#ifdef HAVE_DUCKDB_V2
	['\\'] = true,
#endif
};

static bool pdo_duckdb_nested_varchar_is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

static bool pdo_duckdb_nested_varchar_needs_quotes(const char *p, size_t len)
{
	size_t i;

	if (len == 0) {
		return true;
	}
	if (pdo_duckdb_nested_varchar_is_space(p[0])) {
		return true;
	}
	if (len >= 2 && pdo_duckdb_nested_varchar_is_space(p[len - 1])) {
		return true;
	}
	if (len == 4
			&& (p[0] == 'n' || p[0] == 'N') && (p[1] == 'u' || p[1] == 'U')
			&& (p[2] == 'l' || p[2] == 'L') && (p[3] == 'l' || p[3] == 'L')) {
		return true;
	}
	for (i = 0; i < len; i++) {
		if (pdo_duckdb_varchar_quote_table[(unsigned char)p[i]]) {
			return true;
		}
	}
	return false;
}

static void pdo_duckdb_smart_append_escaped_varchar(smart_str *out, const char *p, size_t len)
{
	if (len == 0) {
		pdo_duckdb_smart_appends(out, "''");
		return;
	}
	if (!pdo_duckdb_nested_varchar_needs_quotes(p, len)) {
		pdo_duckdb_smart_appendl(out, p, len);
		return;
	}
	pdo_duckdb_smart_appendc(out, '\'');
	/* Many quoted labels need no escapes. Keep the same 4 KiB append bound. */
	if (len >= 32 && len <= 4096 && !PDO_DUCKDB_HAS_OOM()
			&& !memchr(p, '\'', len) && !memchr(p, '\\', len)) {
		pdo_duckdb_smart_appendl(out, p, len);
		pdo_duckdb_smart_appendc(out, '\'');
		return;
	}
	/* Bound each append so long quoted values still check deferred OOM. */
	for (size_t start = 0; start < len && !PDO_DUCKDB_HAS_OOM();) {
		size_t limit = start + MIN(len - start, 4096);
		size_t i = start;
		while (i < limit && p[i] != '\'' && p[i] != '\\') {
			i++;
		}
		if (i != start) {
			pdo_duckdb_smart_appendl(out, p + start, i - start);
		}
		if (i < limit) {
			char escaped[2] = { '\\', p[i++] };
			pdo_duckdb_smart_appendl(out, escaped, sizeof(escaped));
		}
		start = i;
	}
	pdo_duckdb_smart_appendc(out, '\'');
}

/* IsRegularCharacter() in DuckDB's blob.cpp. Blob::ToString() writes the other
 * bytes as \xHH. */
static zend_always_inline bool pdo_duckdb_blob_byte_is_regular(unsigned char c)
{
	return c >= 32 && c <= 126 && c != '\\' && c != '\'' && c != '"';
}

static void pdo_duckdb_smart_append_blob(smart_str *out, const char *p, size_t len, bool escape)
{
	static const char hex[] = "0123456789ABCDEF";
	char buf[512];
	size_t used = 0;
	bool regular = true;
	bool quote = false;

	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)p[i];
		if (!pdo_duckdb_blob_byte_is_regular(c)) {
			regular = false;
		} else if (pdo_duckdb_varchar_quote_table[c]) {
			quote = true;
		}
	}
	if (regular) {
		if (escape) {
			pdo_duckdb_smart_append_escaped_varchar(out, p, len);
		} else {
			pdo_duckdb_smart_appendl(out, p, len);
		}
		return;
	}
	/* The \xHH text holds a backslash, which only DuckDB 2.0 quotes. */
	quote = escape && (quote || p[0] == ' ' || p[len - 1] == ' '
		|| pdo_duckdb_varchar_quote_table['\\']);
	if (quote) {
		pdo_duckdb_smart_appendc(out, '\'');
	}
	for (size_t i = 0; i < len && !PDO_DUCKDB_HAS_OOM(); i++) {
		unsigned char c = (unsigned char)p[i];
		if (pdo_duckdb_blob_byte_is_regular(c)) {
			buf[used++] = (char)c;
		} else {
			buf[used++] = '\\';
			if (quote) {
				buf[used++] = '\\';
			}
			buf[used++] = 'x';
			buf[used++] = hex[c >> 4];
			buf[used++] = hex[c & 15];
		}
		if (used > sizeof(buf) - 5) {
			pdo_duckdb_smart_appendl(out, buf, used);
			used = 0;
		}
	}
	pdo_duckdb_smart_appendl(out, buf, used);
	if (quote) {
		pdo_duckdb_smart_appendc(out, '\'');
	}
}

static bool pdo_duckdb_smart_append_enum(const pdo_duckdb_nested_render_type *type,
		void *data, idx_t row, smart_str *out, bool escape)
{
	uint32_t idx = type->enum_two_byte ? ((uint16_t *)data)[row] : ((uint8_t *)data)[row];
	pdd_bridge_bytes *label;

	if (idx >= type->enum_size) {
		return false;
	}
	label = &type->enum_labels[idx];
	if (!label->data && !pdo_duckdb_enum_label(type->logical_type, idx, label)) {
		return false;
	}
	if (escape) {
		pdo_duckdb_smart_append_escaped_varchar(out, label->data, label->length);
	} else {
		pdo_duckdb_smart_appendl(out, label->data, label->length);
	}
	return true;
}

static bool pdo_duckdb_smart_append_fast_scalar(const pdo_duckdb_nested_render_type *type, void *data, idx_t row, smart_str *out, bool escape_varchar)
{
	const duckdb_type tid = type->type;
	bool may_need_quotes = false;
	zval tmp;

	switch (tid) {
		case DUCKDB_TYPE_SQLNULL:
			pdo_duckdb_smart_appends(out, "NULL");
			return true;
		case DUCKDB_TYPE_BOOLEAN:
			pdo_duckdb_smart_appends(out, ((bool *)data)[row] ? "true" : "false");
			return true;
		case DUCKDB_TYPE_TINYINT:
			pdo_duckdb_smart_append_i64(out, ((int8_t *)data)[row]);
			return true;
		case DUCKDB_TYPE_SMALLINT:
			pdo_duckdb_smart_append_i64(out, ((int16_t *)data)[row]);
			return true;
		case DUCKDB_TYPE_INTEGER:
			pdo_duckdb_smart_append_i64(out, ((int32_t *)data)[row]);
			return true;
		case DUCKDB_TYPE_BIGINT:
			pdo_duckdb_smart_append_i64(out, ((int64_t *)data)[row]);
			return true;
		case DUCKDB_TYPE_UTINYINT:
			pdo_duckdb_smart_append_u64(out, ((uint8_t *)data)[row]);
			return true;
		case DUCKDB_TYPE_USMALLINT:
			pdo_duckdb_smart_append_u64(out, ((uint16_t *)data)[row]);
			return true;
		case DUCKDB_TYPE_UINTEGER:
			pdo_duckdb_smart_append_u64(out, ((uint32_t *)data)[row]);
			return true;
		case DUCKDB_TYPE_UBIGINT:
			pdo_duckdb_smart_append_u64(out, ((uint64_t *)data)[row]);
			return true;
		default:
			break;
	}

	switch (tid) {
		case DUCKDB_TYPE_TIME_TZ:
#ifndef HAVE_DUCKDB_V2
		{
			/* DuckDB 1.5 writes the offset +09:00:01 as +09:01. Its renderer
			 * keeps nested text equal to CAST(... AS VARCHAR) there. */
			int32_t offset = duckdb_from_time_tz(((duckdb_time_tz *)data)[row]).offset;
			if (offset % 60 != 0 && offset % 3600 / 60 == 0) {
				return false;
			}
		}
#endif
			ZEND_FALLTHROUGH;
		case DUCKDB_TYPE_TIME_NS:
		case DUCKDB_TYPE_INTERVAL:
			may_need_quotes = escape_varchar;
			ZEND_FALLTHROUGH;
		case DUCKDB_TYPE_HUGEINT:
		case DUCKDB_TYPE_UHUGEINT:
		case DUCKDB_TYPE_DECIMAL:
			ZVAL_UNDEF(&tmp);
			if (!pdo_duckdb_fast_col_to_string(tid, type->logical_type, data, row, &tmp)) {
				return false;
			}
			if (Z_TYPE(tmp) != IS_STRING) {
				zval_ptr_dtor(&tmp);
				return false;
			}
			if (may_need_quotes) {
				pdo_duckdb_smart_append_escaped_varchar(out, Z_STRVAL(tmp), Z_STRLEN(tmp));
			} else {
				pdo_duckdb_smart_appendl(out, Z_STRVAL(tmp), Z_STRLEN(tmp));
			}
			zval_ptr_dtor(&tmp);
			return true;
		case DUCKDB_TYPE_DATE:
		case DUCKDB_TYPE_TIME:
		case DUCKDB_TYPE_TIMESTAMP_S:
		case DUCKDB_TYPE_TIMESTAMP_MS:
		case DUCKDB_TYPE_TIMESTAMP_NS:
		case DUCKDB_TYPE_TIMESTAMP:
		case DUCKDB_TYPE_TIMESTAMP_TZ:
#ifdef HAVE_DUCKDB_V2
		case DUCKDB_TYPE_TIMESTAMP_TZ_NS:
#endif
		{
			char buf[64];
			size_t len;

			if (tid == DUCKDB_TYPE_DATE) {
				if (!pdo_duckdb_format_date_part(((duckdb_date *)data)[row], buf, &len)) {
					return false;
				}
			} else if (tid == DUCKDB_TYPE_TIME) {
				len = pdo_duckdb_format_time_part(duckdb_from_time(((duckdb_time *)data)[row]), buf);
			} else if (!pdo_duckdb_format_timestamp(tid, data, row, buf, &len)) {
				return false;
			}
			if (escape_varchar) {
				pdo_duckdb_smart_append_escaped_varchar(out, buf, len);
			} else {
				pdo_duckdb_smart_appendl(out, buf, len);
			}
			return true;
		}
		case DUCKDB_TYPE_UUID: {
			char uuid[36];

			pdo_duckdb_write_uuid(uuid, ((duckdb_uhugeint *)data)[row]);
			pdo_duckdb_smart_appendl(out, uuid, sizeof(uuid));
			return true;
		}
		case DUCKDB_TYPE_VARCHAR: {
			duckdb_string_t s = ((duckdb_string_t *)data)[row];
			const char *p = duckdb_string_t_data(&s);
			size_t len = (size_t)duckdb_string_t_length(s);

			if (escape_varchar) {
				pdo_duckdb_smart_append_escaped_varchar(out, p, len);
			} else {
				pdo_duckdb_smart_appendl(out, p, len);
			}
			return true;
		}
		case DUCKDB_TYPE_BLOB: {
			duckdb_string_t s = ((duckdb_string_t *)data)[row];

			pdo_duckdb_smart_append_blob(out, duckdb_string_t_data(&s),
				(size_t)duckdb_string_t_length(s), escape_varchar);
			return true;
		}
		case DUCKDB_TYPE_ENUM:
			return pdo_duckdb_smart_append_enum(type, data, row, out, escape_varchar);
		case DUCKDB_TYPE_FLOAT:
		case DUCKDB_TYPE_DOUBLE: {
			char buf[PDD_BRIDGE_FLOAT_TEXT_MAX];
			size_t len = tid == DUCKDB_TYPE_FLOAT
				? pdd_bridge_float_text(((float *)data)[row], buf)
				: pdd_bridge_double_text(((double *)data)[row], buf);

			if (!len) {
				return false;
			}
			pdo_duckdb_smart_appendl(out, buf, len);
			return true;
		}
		default:
			return false;
	}
}

static bool pdo_duckdb_struct_name_is_fast_safe(const char *name)
{
	const unsigned char *p = (const unsigned char *)name;

	if (!name) {
		return false;
	}
	while (*p) {
		if (!((*p >= 'a' && *p <= 'z') ||
				(*p >= 'A' && *p <= 'Z') ||
				(*p >= '0' && *p <= '9') ||
				*p == '_')) {
			return false;
		}
		p++;
	}
	return true;
}

static bool pdo_duckdb_cache_nested_decimal_type(pdo_duckdb_nested_render_type *type, duckdb_logical_type lt)
{
	type->decimal_width = duckdb_decimal_width(lt);
	type->decimal_scale = duckdb_decimal_scale(lt);
	if (!pdo_duckdb_decimal_meta_ok(type->decimal_width, type->decimal_scale)) {
		return false;
	}
	type->decimal_internal = duckdb_decimal_internal_type(lt);
	switch (type->decimal_internal) {
		case DUCKDB_TYPE_SMALLINT:
		case DUCKDB_TYPE_INTEGER:
		case DUCKDB_TYPE_BIGINT:
		case DUCKDB_TYPE_HUGEINT:
			return true;
		default:
			return false;
	}
}

#define PDO_DUCKDB_NESTED_ENUM_LABELS_MAX 1024

static bool pdo_duckdb_cache_nested_enum_type(pdo_duckdb_nested_render_type *type, duckdb_logical_type lt)
{
	type->enum_size = duckdb_enum_dictionary_size(lt);
	/* The labels live for one execution, so a table for a larger dictionary
	 * could cost more than a short result saves. */
	if (type->enum_size > PDO_DUCKDB_NESTED_ENUM_LABELS_MAX) {
		return false;
	}
	type->enum_two_byte = duckdb_enum_internal_type(lt) == DUCKDB_TYPE_USMALLINT;
	type->enum_labels = calloc(type->enum_size, sizeof(*type->enum_labels));
	return type->enum_labels != NULL;
}

static void pdo_duckdb_nested_render_type_destroy(pdo_duckdb_nested_render_type *type)
{
	idx_t i;

	if (!type) {
		return;
	}
	for (i = 0; i < type->child_count; i++) {
		pdo_duckdb_nested_render_type_destroy(type->children[i]);
		if (type->child_names && type->child_names[i]) {
			duckdb_free(type->child_names[i]);
		}
	}
	free(type->children);
	free(type->child_names);
	if (type->enum_labels) {
		for (i = 0; i < type->enum_size; i++) {
			pdd_bridge_bytes_free(&type->enum_labels[i]);
		}
		free(type->enum_labels);
	}
	if (type->owns_logical_type && type->logical_type) {
		duckdb_destroy_logical_type(&type->logical_type);
	}
	free(type);
}

static pdo_duckdb_nested_render_type *pdo_duckdb_nested_render_type_build(
		duckdb_type tid, duckdb_logical_type lt, bool owns_lt)
{
	/* Plain malloc keeps memory_limit bailouts out of the build: a bailout
	 * would strand the native logical types and names of a subtree that is
	 * not yet attached to the statement. */
	pdo_duckdb_nested_render_type *type = calloc(1, sizeof(*type));
	idx_t i;

	if (!type) {
		if (owns_lt) {
			duckdb_destroy_logical_type(&lt);
		}
		return NULL;
	}
	type->type = tid;
	type->logical_type = lt;
	type->owns_logical_type = owns_lt;
	if (tid == DUCKDB_TYPE_STRUCT) {
		bool tuple = false;
		pdd_bridge_error error = {0};
		pdd_bridge_status status = pdd_bridge_type_is_tuple(lt, &tuple, &error);
		pdd_bridge_error_free(&error);
		if (status != PDD_BRIDGE_OK || tuple) {
			pdo_duckdb_nested_render_type_destroy(type);
			return NULL;
		}
	}

	switch (tid) {
		case DUCKDB_TYPE_LIST: {
			duckdb_logical_type child = duckdb_list_type_child_type(lt);
			type->children = calloc(1, sizeof(*type->children));
			if (!type->children) {
				duckdb_destroy_logical_type(&child);
				pdo_duckdb_nested_render_type_destroy(type);
				return NULL;
			}
			type->child_count = 1;
			type->children[0] = pdo_duckdb_nested_render_type_build(
				duckdb_get_type_id(child), child, true);
			if (!type->children[0]) {
				pdo_duckdb_nested_render_type_destroy(type);
				return NULL;
			}
			return type;
		}
		case DUCKDB_TYPE_ARRAY: {
			duckdb_logical_type child = duckdb_array_type_child_type(lt);
			type->children = calloc(1, sizeof(*type->children));
			if (!type->children) {
				duckdb_destroy_logical_type(&child);
				pdo_duckdb_nested_render_type_destroy(type);
				return NULL;
			}
			type->child_count = 1;
			type->children[0] = pdo_duckdb_nested_render_type_build(
				duckdb_get_type_id(child), child, true);
			if (!type->children[0]) {
				pdo_duckdb_nested_render_type_destroy(type);
				return NULL;
			}
			return type;
		}
		case DUCKDB_TYPE_STRUCT:
			type->child_count = duckdb_struct_type_child_count(lt);
			type->children = calloc(type->child_count ? type->child_count : 1, sizeof(*type->children));
			type->child_names = calloc(type->child_count ? type->child_count : 1, sizeof(*type->child_names));
			if (!type->children || !type->child_names) {
				type->child_count = 0;
				pdo_duckdb_nested_render_type_destroy(type);
				return NULL;
			}
			for (i = 0; i < type->child_count; i++) {
				duckdb_logical_type child = duckdb_struct_type_child_type(lt, i);
				char *name = duckdb_struct_type_child_name(lt, i);
				pdd_bridge_bytes full_name = {0};
				pdd_bridge_error error = {0};
				pdd_bridge_status status = pdd_bridge_type_field_name(lt, i, &full_name, &error);
				bool complete = status == PDD_BRIDGE_OK && name && full_name.length == strlen(name);
				pdd_bridge_bytes_free(&full_name);
				pdd_bridge_error_free(&error);
				if (!complete || !pdo_duckdb_struct_name_is_fast_safe(name)) {
					if (name) {
						duckdb_free(name);
					}
					duckdb_destroy_logical_type(&child);
					pdo_duckdb_nested_render_type_destroy(type);
					return NULL;
				}
				type->child_names[i] = name;
				type->children[i] = pdo_duckdb_nested_render_type_build(
					duckdb_get_type_id(child), child, true);
				if (!type->children[i]) {
					pdo_duckdb_nested_render_type_destroy(type);
					return NULL;
				}
			}
			return type;
		case DUCKDB_TYPE_MAP: {
			duckdb_logical_type key = duckdb_map_type_key_type(lt);
			duckdb_logical_type value = duckdb_map_type_value_type(lt);
			type->children = calloc(2, sizeof(*type->children));
			if (!type->children) {
				duckdb_destroy_logical_type(&key);
				duckdb_destroy_logical_type(&value);
				pdo_duckdb_nested_render_type_destroy(type);
				return NULL;
			}
			type->child_count = 2;
			type->children[0] = pdo_duckdb_nested_render_type_build(
				duckdb_get_type_id(key), key, true);
			if (!type->children[0]) {
				duckdb_destroy_logical_type(&value);
				pdo_duckdb_nested_render_type_destroy(type);
				return NULL;
			}
			type->children[1] = pdo_duckdb_nested_render_type_build(
				duckdb_get_type_id(value), value, true);
			if (!type->children[1]) {
				pdo_duckdb_nested_render_type_destroy(type);
				return NULL;
			}
			return type;
		}
		case DUCKDB_TYPE_UNION:
			type->child_count = duckdb_union_type_member_count(lt);
			type->children = calloc(type->child_count ? type->child_count : 1, sizeof(*type->children));
			if (!type->children) {
				type->child_count = 0;
				pdo_duckdb_nested_render_type_destroy(type);
				return NULL;
			}
			for (i = 0; i < type->child_count; i++) {
				duckdb_logical_type member = duckdb_union_type_member_type(lt, i);
				type->children[i] = pdo_duckdb_nested_render_type_build(
					duckdb_get_type_id(member), member, true);
				if (!type->children[i]) {
					pdo_duckdb_nested_render_type_destroy(type);
					return NULL;
				}
			}
			return type;
		case DUCKDB_TYPE_SQLNULL:
		case DUCKDB_TYPE_BOOLEAN:
		case DUCKDB_TYPE_TINYINT:
		case DUCKDB_TYPE_SMALLINT:
		case DUCKDB_TYPE_INTEGER:
		case DUCKDB_TYPE_BIGINT:
		case DUCKDB_TYPE_UTINYINT:
		case DUCKDB_TYPE_USMALLINT:
		case DUCKDB_TYPE_UINTEGER:
		case DUCKDB_TYPE_UBIGINT:
		case DUCKDB_TYPE_HUGEINT:
		case DUCKDB_TYPE_UHUGEINT:
		case DUCKDB_TYPE_DATE:
		case DUCKDB_TYPE_TIMESTAMP_S:
		case DUCKDB_TYPE_TIMESTAMP_MS:
		case DUCKDB_TYPE_TIMESTAMP_NS:
		case DUCKDB_TYPE_TIMESTAMP:
		case DUCKDB_TYPE_TIMESTAMP_TZ:
#ifdef HAVE_DUCKDB_V2
		case DUCKDB_TYPE_TIMESTAMP_TZ_NS:
#endif
		case DUCKDB_TYPE_TIME:
		case DUCKDB_TYPE_FLOAT:
		case DUCKDB_TYPE_DOUBLE:
		case DUCKDB_TYPE_VARCHAR:
		case DUCKDB_TYPE_UUID:
		case DUCKDB_TYPE_BLOB:
		case DUCKDB_TYPE_INTERVAL:
		case DUCKDB_TYPE_TIME_TZ:
		case DUCKDB_TYPE_TIME_NS:
			return type;
		/* BIT stays with DuckDB's renderer: pdo_duckdb_bit_to_string() copies the
		 * whole value at once, and some PHP builds kill the process when such an
		 * allocation passes twice the memory_limit. */
		case DUCKDB_TYPE_ENUM:
			if (pdo_duckdb_cache_nested_enum_type(type, lt)) {
				return type;
			}
			break;
		case DUCKDB_TYPE_DECIMAL:
			if (pdo_duckdb_cache_nested_decimal_type(type, lt)) {
				return type;
			}
			break;
		default:
			break;
	}
	pdo_duckdb_nested_render_type_destroy(type);
	return NULL;
}

/* DuckDB renders a nested UNION member without quotes. */
static bool pdo_duckdb_nested_render_type_is_container(const pdo_duckdb_nested_render_type *type)
{
	switch (type->type) {
		case DUCKDB_TYPE_LIST:
		case DUCKDB_TYPE_ARRAY:
		case DUCKDB_TYPE_STRUCT:
		case DUCKDB_TYPE_MAP:
		case DUCKDB_TYPE_UNION:
		case DUCKDB_TYPE_VARIANT:
			return true;
		default:
			return false;
	}
}

static bool pdo_duckdb_smart_append_nested_decimal(const pdo_duckdb_nested_render_type *type,
		void *data, idx_t row, smart_str *out)
{
	int64_t value;
	char digits[20];
	char buf[PDO_DUCKDB_DECIMAL_TEXT_CAP];
	size_t len;

	switch (type->decimal_internal) {
		case DUCKDB_TYPE_SMALLINT: value = ((int16_t *)data)[row]; break;
		case DUCKDB_TYPE_INTEGER: value = ((int32_t *)data)[row]; break;
		case DUCKDB_TYPE_BIGINT: value = ((int64_t *)data)[row]; break;
		case DUCKDB_TYPE_HUGEINT: {
			duckdb_decimal d = {
				.width = type->decimal_width,
				.scale = type->decimal_scale,
				.value = ((duckdb_hugeint *)data)[row],
			};
			len = pdo_duckdb_write_wide_decimal(buf, d);
			pdo_duckdb_smart_appendl(out, buf, len);
			return true;
		}
		default:
			return false;
	}
	len = pdo_duckdb_format_u64(pdo_duckdb_abs_i64(value), digits);
	len = pdo_duckdb_write_decimal_digits(buf, digits, len, value < 0,
		type->decimal_width, type->decimal_scale);
	pdo_duckdb_smart_appendl(out, buf, len);
	return true;
}

/* Renders count leaf cells of a scalar child vector, looking up its validity
 * mask and data once instead of once per element. */
static bool pdo_duckdb_fast_nested_leaves_to_smart_str(duckdb_vector child, idx_t start,
		idx_t count, const pdo_duckdb_nested_render_type *type, smart_str *out, bool escape_varchar)
{
	uint64_t *validity = duckdb_vector_get_validity(child);
	void *data = duckdb_vector_get_data(child);
	idx_t i;

	if (type->type == DUCKDB_TYPE_BOOLEAN) {
		const bool *values = data;
		for (i = 0; i < count; i++) {
			idx_t row = start + i;
			if (PDO_DUCKDB_HAS_OOM()) return false;
			if (i) pdo_duckdb_smart_appendl(out, ", ", 2);
			if (validity && !duckdb_validity_row_is_valid(validity, row)) {
				pdo_duckdb_smart_appendl(out, "NULL", 4);
			} else if (values[row]) {
				pdo_duckdb_smart_appendl(out, "true", 4);
			} else {
				pdo_duckdb_smart_appendl(out, "false", 5);
			}
		}
		return true;
	}

	for (i = 0; i < count; i++) {
		idx_t row = start + i;

		if (PDO_DUCKDB_HAS_OOM()) return false;
		if (i) {
			pdo_duckdb_smart_appends(out, ", ");
		}
		if (validity && !duckdb_validity_row_is_valid(validity, row)) {
			pdo_duckdb_smart_appends(out, "NULL");
		} else if (type->type == DUCKDB_TYPE_DECIMAL) {
			if (!pdo_duckdb_smart_append_nested_decimal(type, data, row, out)) return false;
		} else if (!pdo_duckdb_smart_append_fast_scalar(
				type, data, row, out, escape_varchar)) {
			return false;
		}
	}
	return true;
}

/* Cached vector views are only used for scalar MAP children rendered by the
 * generic scalar writer; DECIMAL has its own cached type formatting path. */
static bool pdo_duckdb_fast_nested_map_leaf_type(const pdo_duckdb_nested_render_type *type)
{
	return type->type != DUCKDB_TYPE_DECIMAL && !pdo_duckdb_nested_render_type_is_container(type);
}

static zend_always_inline bool pdo_duckdb_fast_nested_map_leaf(
		const pdo_duckdb_nested_render_type *type, void *data, uint64_t *validity, idx_t row, smart_str *out)
{
	if (PDO_DUCKDB_HAS_OOM()) return false;

	if (validity && !duckdb_validity_row_is_valid(validity, row)) {
		pdo_duckdb_smart_appends(out, "NULL");
		return true;
	}
	return pdo_duckdb_smart_append_fast_scalar(type, data, row, out, true);
}

static bool pdo_duckdb_fast_nested_map_leaves(duckdb_vector kvec, duckdb_vector vvec,
		duckdb_list_entry e, const pdo_duckdb_nested_render_type *type, smart_str *out)
{
	uint64_t *kvalidity = duckdb_vector_get_validity(kvec);
	uint64_t *vvalidity = duckdb_vector_get_validity(vvec);
	void *kdata = duckdb_vector_get_data(kvec);
	void *vdata = duckdb_vector_get_data(vvec);
	idx_t i;

	for (i = 0; i < e.length; i++) {
		idx_t row = e.offset + i;

		if (i) {
			pdo_duckdb_smart_appends(out, ", ");
		}
		if (!pdo_duckdb_fast_nested_map_leaf(type->children[0], kdata, kvalidity, row, out)) {
			return false;
		}
		pdo_duckdb_smart_appendc(out, '=');
		if (!pdo_duckdb_fast_nested_map_leaf(type->children[1], vdata, vvalidity, row, out)) {
			return false;
		}
	}
	return true;
}

static bool pdo_duckdb_fast_nested_cell_to_smart_str(duckdb_vector vec, idx_t row,
		const pdo_duckdb_nested_render_type *type, smart_str *out, bool escape_varchar)
{
	uint64_t *validity = duckdb_vector_get_validity(vec);
	void *data;

	if (PDO_DUCKDB_HAS_OOM()) return false;

	if (validity && !duckdb_validity_row_is_valid(validity, row)) {
		pdo_duckdb_smart_appends(out, "NULL");
		return true;
	}

	data = duckdb_vector_get_data(vec);

	switch (type->type) {
		case DUCKDB_TYPE_LIST: {
			duckdb_list_entry e = ((duckdb_list_entry *)data)[row];
			duckdb_vector child = duckdb_list_vector_get_child(vec);
			idx_t child_size = duckdb_list_vector_get_size(vec);
			idx_t i;

			if (e.offset > child_size || e.length > child_size - e.offset) {
				return false;
			}

			pdo_duckdb_smart_appendc(out, '[');
			if (!pdo_duckdb_nested_render_type_is_container(type->children[0])) {
				if (!pdo_duckdb_fast_nested_leaves_to_smart_str(
						child, e.offset, e.length, type->children[0], out, true)) {
					return false;
				}
				pdo_duckdb_smart_appendc(out, ']');
				return true;
			}
			for (i = 0; i < e.length; i++) {
				if (i) {
					pdo_duckdb_smart_appends(out, ", ");
				}
				if (!pdo_duckdb_fast_nested_cell_to_smart_str(
						child, e.offset + i, type->children[0], out, true)) {
					return false;
				}
			}
			pdo_duckdb_smart_appendc(out, ']');
			return true;
		}
		case DUCKDB_TYPE_ARRAY: {
			/* DuckDB 2.0 quotes ARRAY leaves like LIST; 1.5 joins them raw. */
#ifdef HAVE_DUCKDB_V2
			const bool escape_children = true;
#else
			const bool escape_children = false;
#endif
			idx_t n = duckdb_array_type_array_size(type->logical_type);
			duckdb_vector child = duckdb_array_vector_get_child(vec);
			idx_t base, i;

			if (n && row > (idx_t)-1 / n) {
				return false;
			}

			base = row * n;
			pdo_duckdb_smart_appendc(out, '[');
			if (!pdo_duckdb_nested_render_type_is_container(type->children[0])) {
				if (!pdo_duckdb_fast_nested_leaves_to_smart_str(
						child, base, n, type->children[0], out, escape_children)) {
					return false;
				}
				pdo_duckdb_smart_appendc(out, ']');
				return true;
			}
			for (i = 0; i < n; i++) {
				if (i) {
					pdo_duckdb_smart_appends(out, ", ");
				}
				if (!pdo_duckdb_fast_nested_cell_to_smart_str(
						child, base + i, type->children[0], out, escape_children)) {
					return false;
				}
			}
			pdo_duckdb_smart_appendc(out, ']');
			return true;
		}
		case DUCKDB_TYPE_STRUCT: {
			idx_t i;

			pdo_duckdb_smart_appendc(out, '{');
			for (i = 0; i < type->child_count; i++) {
				duckdb_vector child = duckdb_struct_vector_get_child(vec, i);

				if (i) {
					pdo_duckdb_smart_appends(out, ", ");
				}
				pdo_duckdb_smart_appendc(out, '\'');
				pdo_duckdb_smart_appends(out, type->child_names[i]);
				pdo_duckdb_smart_appends(out, "': ");
				if (!pdo_duckdb_fast_nested_cell_to_smart_str(
						child, row, type->children[i], out, true)) {
					return false;
				}
			}
			pdo_duckdb_smart_appendc(out, '}');
			return true;
		}
		case DUCKDB_TYPE_MAP: {
			duckdb_list_entry e = ((duckdb_list_entry *)data)[row];
			idx_t entries_size = duckdb_list_vector_get_size(vec);
			duckdb_vector entries, kvec, vvec;
			idx_t i;

			if (e.offset > entries_size || e.length > entries_size - e.offset) {
				return false;
			}

			entries = duckdb_list_vector_get_child(vec);
			kvec = duckdb_struct_vector_get_child(entries, 0);
			vvec = duckdb_struct_vector_get_child(entries, 1);

			pdo_duckdb_smart_appendc(out, '{');
			if (e.length > 1
					&& pdo_duckdb_fast_nested_map_leaf_type(type->children[0])
					&& pdo_duckdb_fast_nested_map_leaf_type(type->children[1])) {
				if (!pdo_duckdb_fast_nested_map_leaves(kvec, vvec, e, type, out)) {
					return false;
				}
				pdo_duckdb_smart_appendc(out, '}');
				return true;
			}
			for (i = 0; i < e.length; i++) {
				if (i) {
					pdo_duckdb_smart_appends(out, ", ");
				}
				if (!pdo_duckdb_fast_nested_cell_to_smart_str(
						kvec, e.offset + i, type->children[0], out, true)) {
					return false;
				}
				pdo_duckdb_smart_appendc(out, '=');
				if (!pdo_duckdb_fast_nested_cell_to_smart_str(
						vvec, e.offset + i, type->children[1], out, true)) {
					return false;
				}
			}
			pdo_duckdb_smart_appendc(out, '}');
			return true;
		}
		case DUCKDB_TYPE_UNION: {
			duckdb_vector tag_vec = duckdb_struct_vector_get_child(vec, 0);
			void *tag_data = duckdb_vector_get_data(tag_vec);
			idx_t tag = (idx_t)((uint8_t *)tag_data)[row];
			duckdb_vector member_vec;

			if (tag >= type->child_count) {
				return false;
			}

			member_vec = duckdb_struct_vector_get_child(vec, tag + 1);
			return pdo_duckdb_fast_nested_cell_to_smart_str(
				member_vec, row, type->children[tag], out,
				escape_varchar && pdd_bridge_union_members_quoted()
					&& !pdo_duckdb_nested_render_type_is_container(type->children[tag]));
		}
		case DUCKDB_TYPE_DECIMAL:
			return pdo_duckdb_smart_append_nested_decimal(type, data, row, out);
		default:
			return pdo_duckdb_smart_append_fast_scalar(
				type, data, row, out, escape_varchar);
	}
}

static bool pdo_duckdb_fast_nested_col_to_string(duckdb_vector vec, idx_t row,
		const pdo_duckdb_nested_render_type *type, zval *result)
{
	smart_str out = {0};

	switch (type->type) {
		case DUCKDB_TYPE_LIST:
		case DUCKDB_TYPE_ARRAY:
		case DUCKDB_TYPE_STRUCT:
		case DUCKDB_TYPE_MAP:
		case DUCKDB_TYPE_UNION:
			break;
		default:
			return false;
	}

	/* escape_varchar describes the cell's parent: a top-level UNION has none. */
	if (!pdo_duckdb_fast_nested_cell_to_smart_str(vec, row, type, &out, false)
			|| PDO_DUCKDB_HAS_OOM()) {
		smart_str_free(&out);
		return false;
	}

	ZVAL_STR(result, smart_str_extract(&out));
	return true;
}

/* GEOMETRY elements are encoded as VARCHAR hex (the C API has no geometry
 * value constructor), and duckdb_create_*_value rejects values whose type
 * differs from the declared child type, so a container with a GEOMETRY child
 * would come back NULL. This rebuilds the container type with VARCHAR in place
 * of GEOMETRY; element recursion still uses the original types. Borrows lt; on
 * true *out owns a fresh logical type, otherwise *out is untouched. */
static bool pdo_duckdb_substitute_geometry(duckdb_logical_type lt, duckdb_logical_type *out)
{
	duckdb_type tid = duckdb_get_type_id(lt);
	idx_t i;

	if (tid == DUCKDB_TYPE_GEOMETRY) {
		*out = duckdb_create_logical_type(DUCKDB_TYPE_VARCHAR);
		return true;
	}
	if (tid == DUCKDB_TYPE_LIST) {
		duckdb_logical_type child = duckdb_list_type_child_type(lt);
		duckdb_logical_type sub;
		bool changed = pdo_duckdb_substitute_geometry(child, &sub);
		if (changed) {
			*out = duckdb_create_list_type(sub);
			duckdb_destroy_logical_type(&sub);
		}
		duckdb_destroy_logical_type(&child);
		return changed;
	}
	if (tid == DUCKDB_TYPE_ARRAY) {
		duckdb_logical_type child = duckdb_array_type_child_type(lt);
		duckdb_logical_type sub;
		bool changed = pdo_duckdb_substitute_geometry(child, &sub);
		if (changed) {
			*out = duckdb_create_array_type(sub, duckdb_array_type_array_size(lt));
			duckdb_destroy_logical_type(&sub);
		}
		duckdb_destroy_logical_type(&child);
		return changed;
	}
	if (tid == DUCKDB_TYPE_STRUCT) {
		idx_t n = duckdb_struct_type_child_count(lt);
		duckdb_logical_type *members = n ? emalloc(sizeof(*members) * n) : NULL;
		const char **names = n ? emalloc(sizeof(*names) * n) : NULL;
		bool changed = false;
		for (i = 0; i < n; i++) {
			duckdb_logical_type child = duckdb_struct_type_child_type(lt, i);
			duckdb_logical_type sub;
			names[i] = duckdb_struct_type_child_name(lt, i);
			if (pdo_duckdb_substitute_geometry(child, &sub)) {
				members[i] = sub;
				duckdb_destroy_logical_type(&child);
				changed = true;
			} else {
				members[i] = child;
			}
		}
		if (changed) {
			*out = duckdb_create_struct_type(members, names, n);
		}
		for (i = 0; i < n; i++) {
			duckdb_destroy_logical_type(&members[i]);
			duckdb_free((void *)names[i]);
		}
		if (members) {
			efree(members);
		}
		if (names) {
			efree(names);
		}
		return changed;
	}
	if (tid == DUCKDB_TYPE_MAP) {
		duckdb_logical_type key = duckdb_map_type_key_type(lt);
		duckdb_logical_type value = duckdb_map_type_value_type(lt);
		duckdb_logical_type skey, svalue;
		bool changed = false;
		if (pdo_duckdb_substitute_geometry(key, &skey)) {
			changed = true;
		} else {
			skey = key;
		}
		if (pdo_duckdb_substitute_geometry(value, &svalue)) {
			changed = true;
		} else {
			svalue = value;
		}
		if (changed) {
			*out = duckdb_create_map_type(skey, svalue);
		}
		/* skey/svalue alias key/value when unchanged; destroy exactly once. */
		if (skey != key) {
			duckdb_destroy_logical_type(&skey);
		}
		if (svalue != value) {
			duckdb_destroy_logical_type(&svalue);
		}
		duckdb_destroy_logical_type(&key);
		duckdb_destroy_logical_type(&value);
		return changed;
	}
	if (tid == DUCKDB_TYPE_UNION) {
		idx_t n = duckdb_union_type_member_count(lt);
		duckdb_logical_type *members = n ? emalloc(sizeof(*members) * n) : NULL;
		const char **names = n ? emalloc(sizeof(*names) * n) : NULL;
		bool changed = false;
		for (i = 0; i < n; i++) {
			duckdb_logical_type member = duckdb_union_type_member_type(lt, i);
			duckdb_logical_type sub;
			names[i] = duckdb_union_type_member_name(lt, i);
			if (pdo_duckdb_substitute_geometry(member, &sub)) {
				members[i] = sub;
				duckdb_destroy_logical_type(&member);
				changed = true;
			} else {
				members[i] = member;
			}
		}
		if (changed) {
			*out = duckdb_create_union_type(members, names, n);
		}
		for (i = 0; i < n; i++) {
			duckdb_destroy_logical_type(&members[i]);
			duckdb_free((void *)names[i]);
		}
		if (members) {
			efree(members);
		}
		if (names) {
			efree(names);
		}
		return changed;
	}
	return false;
}

static duckdb_value pdo_duckdb_cell_to_value_typed(duckdb_vector vec, idx_t row,
		duckdb_logical_type lt, bool destroy_lt, bool *unsupported_variant)
{
	duckdb_type tid = duckdb_get_type_id(lt);
	uint64_t *validity = duckdb_vector_get_validity(vec);
	void *data;
	duckdb_value ret;

	if (validity && !duckdb_validity_row_is_valid(validity, row)) {
		if (destroy_lt) {
			duckdb_destroy_logical_type(&lt);
		}
		return duckdb_create_null_value();
	}

	data = duckdb_vector_get_data(vec);

	switch (tid) {
		case DUCKDB_TYPE_BOOLEAN:   ret = duckdb_create_bool(((bool *)data)[row]); break;
		case DUCKDB_TYPE_TINYINT:   ret = duckdb_create_int8(((int8_t *)data)[row]); break;
		case DUCKDB_TYPE_SMALLINT:  ret = duckdb_create_int16(((int16_t *)data)[row]); break;
		case DUCKDB_TYPE_INTEGER:   ret = duckdb_create_int32(((int32_t *)data)[row]); break;
		case DUCKDB_TYPE_BIGINT:    ret = duckdb_create_int64(((int64_t *)data)[row]); break;
		case DUCKDB_TYPE_UTINYINT:  ret = duckdb_create_uint8(((uint8_t *)data)[row]); break;
		case DUCKDB_TYPE_USMALLINT: ret = duckdb_create_uint16(((uint16_t *)data)[row]); break;
		case DUCKDB_TYPE_UINTEGER:  ret = duckdb_create_uint32(((uint32_t *)data)[row]); break;
		case DUCKDB_TYPE_UBIGINT:   ret = duckdb_create_uint64(((uint64_t *)data)[row]); break;
		case DUCKDB_TYPE_HUGEINT:   ret = duckdb_create_hugeint(((duckdb_hugeint *)data)[row]); break;
		case DUCKDB_TYPE_UHUGEINT:  ret = duckdb_create_uhugeint(((duckdb_uhugeint *)data)[row]); break;
		case DUCKDB_TYPE_FLOAT:     ret = duckdb_create_float(((float *)data)[row]); break;
		case DUCKDB_TYPE_DOUBLE:    ret = duckdb_create_double(((double *)data)[row]); break;
		case DUCKDB_TYPE_DATE:      ret = duckdb_create_date(((duckdb_date *)data)[row]); break;
		case DUCKDB_TYPE_TIME:      ret = duckdb_create_time(((duckdb_time *)data)[row]); break;
		case DUCKDB_TYPE_TIME_TZ:   ret = duckdb_create_time_tz_value(((duckdb_time_tz *)data)[row]); break;
		case DUCKDB_TYPE_TIMESTAMP: ret = duckdb_create_timestamp(((duckdb_timestamp *)data)[row]); break;
		case DUCKDB_TYPE_TIMESTAMP_TZ: ret = duckdb_create_timestamp_tz(((duckdb_timestamp *)data)[row]); break;
		case DUCKDB_TYPE_INTERVAL:  ret = duckdb_create_interval(((duckdb_interval *)data)[row]); break;
		case DUCKDB_TYPE_TIMESTAMP_S: {
			duckdb_timestamp_s t; t.seconds = ((int64_t *)data)[row];
			ret = duckdb_create_timestamp_s(t); break;
		}
		case DUCKDB_TYPE_TIMESTAMP_MS: {
			duckdb_timestamp_ms t; t.millis = ((int64_t *)data)[row];
			ret = duckdb_create_timestamp_ms(t); break;
		}
		case DUCKDB_TYPE_TIMESTAMP_NS: {
			duckdb_timestamp_ns t; t.nanos = ((int64_t *)data)[row];
			ret = duckdb_create_timestamp_ns(t); break;
		}
		case DUCKDB_TYPE_TIME_NS: {
			duckdb_time_ns t; t.nanos = ((int64_t *)data)[row];
			ret = duckdb_create_time_ns(t); break;
		}
#ifdef HAVE_DUCKDB_V2
		case DUCKDB_TYPE_TIMESTAMP_TZ_NS: {
			duckdb_timestamp_ns t; t.nanos = ((int64_t *)data)[row];
			ret = duckdb_create_timestamp_tz_ns(t); break;
		}
#endif
		case DUCKDB_TYPE_UUID: {
			/* DuckDB stores UUIDs as int128 with the sign bit flipped so they
			 * sort correctly; duckdb_create_uuid() wants the logical value. */
			duckdb_uhugeint u = ((duckdb_uhugeint *)data)[row];
			u.upper ^= ((uint64_t)1 << 63);
			ret = duckdb_create_uuid(u);
			break;
		}
		case DUCKDB_TYPE_DECIMAL:   ret = pdo_duckdb_decimal_value(lt, data, row); break;
		case DUCKDB_TYPE_ENUM:      ret = pdo_duckdb_enum_value(lt, data, row); break;

		case DUCKDB_TYPE_VARCHAR: {
			duckdb_string_t s = ((duckdb_string_t *)data)[row];
			ret = duckdb_create_varchar_length(duckdb_string_t_data(&s), duckdb_string_t_length(s));
			break;
		}
		case DUCKDB_TYPE_BLOB: {
			duckdb_string_t s = ((duckdb_string_t *)data)[row];
			ret = duckdb_create_blob((const uint8_t *)duckdb_string_t_data(&s), duckdb_string_t_length(s));
			break;
		}
		case DUCKDB_TYPE_BIT: {
			duckdb_string_t s = ((duckdb_string_t *)data)[row];
			duckdb_bit b;
			b.data = (uint8_t *)duckdb_string_t_data(&s);
			b.size = duckdb_string_t_length(s);
			/* The first byte is a pad-bit-count header; a zero-length BIT (only
			 * from a corrupt file) would make create_bit read data[0] out of
			 * bounds. */
			if (b.size == 0) {
				ret = duckdb_create_null_value();
				break;
			}
			ret = duckdb_create_bit(b);
			break;
		}
		case DUCKDB_TYPE_BIGNUM: {	/* the VARINT SQL type */
			/* DuckDB stores VARINT as a blob: a 3-byte header whose top bit is the
			 * sign (1 = positive), then the big-endian magnitude. Negative values
			 * are stored bitwise-complemented so byte order matches numeric order,
			 * so flip the magnitude bytes back. duckdb_create_bignum wants the plain
			 * big-endian absolute value + is_negative. */
			duckdb_string_t s = ((duckdb_string_t *)data)[row];
			const uint8_t *raw = (const uint8_t *)duckdb_string_t_data(&s);
			idx_t len = duckdb_string_t_length(s);

			if (len < 3) {
				ret = duckdb_create_null_value();
			} else {
				bool is_negative = (raw[0] & 0x80) == 0;
				idx_t mlen = len - 3;
				uint8_t *mag = emalloc(mlen ? mlen : 1);
				duckdb_bignum bn;
				idx_t i;

				for (i = 0; i < mlen; i++) {
					mag[i] = is_negative ? (uint8_t)~raw[3 + i] : raw[3 + i];
				}
				if (mlen == 0) {	/* zero magnitude */
					mag[0] = 0;
					mlen = 1;
					is_negative = false;
				}
				bn.data = mag;
				bn.size = mlen;
				bn.is_negative = is_negative;
				ret = duckdb_create_bignum(bn);
				efree(mag);
			}
			break;
		}
		case DUCKDB_TYPE_GEOMETRY: {
			/* The C API has no WKB->WKT renderer, so expose the WKB bytes as
			 * uppercase hex, which round-trips via ST_GeomFromHEXWKB(). */
			static const char hexd[] = "0123456789ABCDEF";
			duckdb_string_t s = ((duckdb_string_t *)data)[row];
			const uint8_t *raw = (const uint8_t *)duckdb_string_t_data(&s);
			idx_t len = duckdb_string_t_length(s);
			char *hex;
			idx_t i;
			if (len > ((idx_t)SIZE_MAX - 1) / 2) {
				ret = duckdb_create_null_value();
				break;
			}
			hex = emalloc((size_t)len * 2 + 1);
			for (i = 0; i < len; i++) {
				hex[i * 2]     = hexd[raw[i] >> 4];
				hex[i * 2 + 1] = hexd[raw[i] & 0x0F];
			}
			ret = duckdb_create_varchar_length(hex, len * 2);
			efree(hex);
			break;
		}

		case DUCKDB_TYPE_LIST: {
			duckdb_list_entry e = ((duckdb_list_entry *)data)[row];
			duckdb_vector child = duckdb_list_vector_get_child(vec);
			idx_t child_size = duckdb_list_vector_get_size(vec);
		duckdb_logical_type ct = duckdb_list_type_child_type(lt);
		duckdb_value *vals;
			idx_t i;
			/* A corrupt storage file can break the {offset,length} invariant. */
			if (e.offset > child_size || e.length > child_size - e.offset) {
				duckdb_destroy_logical_type(&ct);
				ret = duckdb_create_null_value();
				break;
			}
		/* always non-NULL: create_list_value() segfaults on a NULL values
		 * pointer, so an empty list must still pass a valid buffer. */
		duckdb_logical_type decl = ct;
		bool geo_sub = pdo_duckdb_substitute_geometry(ct, &decl);
		vals = emalloc(sizeof(duckdb_value) * (e.length ? e.length : 1));
			for (i = 0; i < e.length; i++) {
				vals[i] = pdo_duckdb_cell_to_value_typed(
					child, e.offset + i, ct, false, unsupported_variant);
			}
		ret = duckdb_create_list_value(geo_sub ? decl : ct, vals, e.length);
		for (i = 0; i < e.length; i++) {
			duckdb_destroy_value(&vals[i]);
		}
		efree(vals);
		if (geo_sub) {
			duckdb_destroy_logical_type(&decl);
		}
		duckdb_destroy_logical_type(&ct);
			break;
		}
		case DUCKDB_TYPE_ARRAY: {
			idx_t n = duckdb_array_type_array_size(lt);
			duckdb_vector child = duckdb_array_vector_get_child(vec);
			duckdb_logical_type ct = duckdb_array_type_child_type(lt);
			duckdb_value *vals;
			idx_t base, i;

			if (n && row > (idx_t)-1 / n) {
				duckdb_destroy_logical_type(&ct);
				ret = duckdb_create_null_value();
				break;
			}

		vals = emalloc(sizeof(duckdb_value) * (n ? n : 1));
		base = row * n;
		for (i = 0; i < n; i++) {
			vals[i] = pdo_duckdb_cell_to_value_typed(
				child, base + i, ct, false, unsupported_variant);
		}
		{
			duckdb_logical_type decl = ct;
			bool geo_sub = pdo_duckdb_substitute_geometry(ct, &decl);
			ret = duckdb_create_array_value(geo_sub ? decl : ct, vals, n);
			if (geo_sub) {
				duckdb_destroy_logical_type(&decl);
			}
		}
		for (i = 0; i < n; i++) {
			duckdb_destroy_value(&vals[i]);
		}
		efree(vals);
		duckdb_destroy_logical_type(&ct);
			break;
		}
		case DUCKDB_TYPE_STRUCT: {
			idx_t n = duckdb_struct_type_child_count(lt);
#ifdef HAVE_DUCKDB_V2
			/* create_struct_value() returns NULL for a NULL values pointer, which
			 * a zero-field STRUCT would otherwise pass. */
			duckdb_value *vals = emalloc(sizeof(duckdb_value) * (n ? n : 1));
#else
			duckdb_value *vals = n ? emalloc(sizeof(duckdb_value) * n) : NULL;
#endif
			idx_t i;
			for (i = 0; i < n; i++) {
				duckdb_vector child = duckdb_struct_vector_get_child(vec, i);
				duckdb_logical_type ct = duckdb_struct_type_child_type(lt, i);
				vals[i] = pdo_duckdb_cell_to_value_typed(
					child, row, ct, false, unsupported_variant);
				duckdb_destroy_logical_type(&ct);
			}
		{
			duckdb_logical_type decl = lt;
			bool geo_sub = pdo_duckdb_substitute_geometry(lt, &decl);
			ret = duckdb_create_struct_value(geo_sub ? decl : lt, vals);
			if (geo_sub) {
				duckdb_destroy_logical_type(&decl);
			}
		}
			for (i = 0; i < n; i++) {
				duckdb_destroy_value(&vals[i]);
			}
			if (vals) {
				efree(vals);
			}
			break;
		}
		case DUCKDB_TYPE_MAP: {
			/* MAP is physically LIST<STRUCT<key, value>>. */
			duckdb_list_entry e = ((duckdb_list_entry *)data)[row];
			idx_t entries_size = duckdb_list_vector_get_size(vec);
			duckdb_vector entries, kvec, vvec;
			duckdb_value *keys, *vals;
			idx_t i;
			/* clamp a corrupt {offset,length} against the entries vector. */
			if (e.offset > entries_size || e.length > entries_size - e.offset) {
				ret = duckdb_create_null_value();
				break;
			}
			entries = duckdb_list_vector_get_child(vec);
			kvec = duckdb_struct_vector_get_child(entries, 0);
			vvec = duckdb_struct_vector_get_child(entries, 1);
			duckdb_logical_type kt = duckdb_map_type_key_type(lt);
			duckdb_logical_type vt = duckdb_map_type_value_type(lt);
		keys = emalloc(sizeof(duckdb_value) * (e.length ? e.length : 1));
		vals = emalloc(sizeof(duckdb_value) * (e.length ? e.length : 1));
			for (i = 0; i < e.length; i++) {
				keys[i] = pdo_duckdb_cell_to_value_typed(
					kvec, e.offset + i, kt, false, unsupported_variant);
				vals[i] = pdo_duckdb_cell_to_value_typed(
					vvec, e.offset + i, vt, false, unsupported_variant);
			}
		{
			duckdb_logical_type decl = lt;
			bool geo_sub = pdo_duckdb_substitute_geometry(lt, &decl);
			ret = duckdb_create_map_value(geo_sub ? decl : lt, keys, vals, e.length);
			if (geo_sub) {
				duckdb_destroy_logical_type(&decl);
			}
		}
			for (i = 0; i < e.length; i++) {
				duckdb_destroy_value(&keys[i]);
				duckdb_destroy_value(&vals[i]);
			}
			efree(keys);
			efree(vals);
			duckdb_destroy_logical_type(&kt);
			duckdb_destroy_logical_type(&vt);
			break;
		}

		case DUCKDB_TYPE_UNION: {
			/* UNION is physically a STRUCT: child 0 is the UTINYINT tag, children
			 * 1..n are the members. */
			duckdb_vector tag_vec = duckdb_struct_vector_get_child(vec, 0);
			void *tag_data = duckdb_vector_get_data(tag_vec);
			idx_t tag = (idx_t)((uint8_t *)tag_data)[row];
			duckdb_vector member_vec;
			/* duckdb_struct_vector_get_child does no bounds check, and a corrupt
			 * file can carry a tag past the member count. */
			if (tag >= duckdb_union_type_member_count(lt)) {
				ret = duckdb_create_null_value();
				break;
			}
			member_vec = duckdb_struct_vector_get_child(vec, tag + 1);
			duckdb_logical_type mt = duckdb_union_type_member_type(lt, tag);
			duckdb_value member = pdo_duckdb_cell_to_value_typed(
				member_vec, row, mt, false, unsupported_variant);
		{
			duckdb_logical_type decl = lt;
			bool geo_sub = pdo_duckdb_substitute_geometry(lt, &decl);
			ret = duckdb_create_union_value(geo_sub ? decl : lt, tag, member);
			if (geo_sub) {
				duckdb_destroy_logical_type(&decl);
			}
		}
			duckdb_destroy_value(&member);
			duckdb_destroy_logical_type(&mt);
			break;
		}

		case DUCKDB_TYPE_VARIANT:
			if (unsupported_variant) {
				*unsupported_variant = true;
			}
			ret = duckdb_create_null_value();
			break;

		default:
			/* Unknown/unsupported type: surface as SQL NULL rather than crash. */
			ret = duckdb_create_null_value();
			break;
	}

	if (destroy_lt) {
		duckdb_destroy_logical_type(&lt);
	}
	return ret;
}
/* }}} */

static bool pdo_duckdb_stmt_column_has_scalar_binding(pdo_stmt_t *stmt, idx_t column)
{
	struct pdo_bound_param_data *param;
	if (!stmt->bound_columns) { return false; }
	ZEND_HASH_FOREACH_PTR(stmt->bound_columns, param) {
		if (param->paramno < 0 || (idx_t)param->paramno != column) { continue; }
		switch (PDO_PARAM_TYPE(param->param_type)) {
			case PDO_PARAM_NULL:
			case PDO_PARAM_BOOL:
			case PDO_PARAM_INT:
			case PDO_PARAM_STR:
			case PDO_PARAM_LOB:
				return true;
			default:
				break;
		}
	} ZEND_HASH_FOREACH_END();
	return false;
}

enum {
	PDO_DUCKDB_NATIVE_UNKNOWN = 0,
	PDO_DUCKDB_NATIVE_SCALAR,
	PDO_DUCKDB_NATIVE_STRUCTURED,
};

/* The range of stored values that the fast renderers and duckdb_get_varchar()
 * accept; false for types that cannot leave it. */
static bool pdo_duckdb_timestamp_limits(duckdb_type tid, int64_t *low, int64_t *high)
{
	int64_t scale;

	switch (tid) {
		case DUCKDB_TYPE_TIMESTAMP_S: scale = INT64_C(1000000); break;
		case DUCKDB_TYPE_TIMESTAMP_MS: scale = INT64_C(1000); break;
		case DUCKDB_TYPE_TIMESTAMP:
		case DUCKDB_TYPE_TIMESTAMP_TZ: scale = 1; break;
		default: return false;
	}
	*low = PDO_DUCKDB_MIN_TIMESTAMP_MICROS / scale;
	*high = INT64_MAX / scale;
	return true;
}

/* One pass per chunk keeps the per-row check off the normal path. NULL slots
 * may match, which only makes pdo_duckdb_stmt_render_timestamps() run. */
static bool pdo_duckdb_chunk_has_extreme_timestamp(pdo_duckdb_stmt *S)
{
	for (idx_t c = 0; c < S->col_count; c++) {
		int64_t low, high;
		const int64_t *data;
		bool found = false;

		if (!pdo_duckdb_timestamp_limits(S->col_types[c], &low, &high)) {
			continue;
		}
		data = duckdb_vector_get_data(duckdb_data_chunk_get_vector(S->chunk, c));
		for (idx_t row = 0; row < S->chunk_size; row++) {
			found |= data[row] < low || data[row] > high;
		}
		if (found) {
			return true;
		}
	}
	return false;
}

/* get_col() cannot fail, so render a top-level timestamp the fast renderers
 * refuse here, with DuckDB's own text or error. Nested values get the same from
 * the eager conversion. */
static zend_result pdo_duckdb_stmt_render_timestamps(pdo_duckdb_stmt *S, zend_string **error)
{
	for (idx_t c = 0; c < S->col_count; c++) {
		int64_t low, high, value;
		duckdb_vector vector;
		uint64_t *validity;

		if (!pdo_duckdb_timestamp_limits(S->col_types[c], &low, &high)) {
			continue;
		}
		vector = duckdb_data_chunk_get_vector(S->chunk, c);
		validity = duckdb_vector_get_validity(vector);
		if (validity && !duckdb_validity_row_is_valid(validity, S->cur)) {
			continue;
		}
		value = ((int64_t *)duckdb_vector_get_data(vector))[S->cur];
		/* +/-INT64_MAX are the infinities in every unit. */
		if ((value >= low && value <= high) || value == INT64_MAX || value == -INT64_MAX) {
			continue;
		}
		if (S->col_types[c] == DUCKDB_TYPE_TIMESTAMP_S || S->col_types[c] == DUCKDB_TYPE_TIMESTAMP_MS) {
			bool seconds = S->col_types[c] == DUCKDB_TYPE_TIMESTAMP_S;
			duckdb_timestamp scaled;

			/* Past the microsecond range, only a database written through
			 * DuckDB's value API. Name the failed step as DuckDB 1.5 does. */
			if (!pdo_duckdb_scaled_timestamp(value, seconds ? INT64_C(1000000) : INT64_C(1000), &scaled)) {
				*error = seconds
					? ZSTR_INIT_LITERAL("Conversion Error: Could not convert Timestamp(S) to Timestamp(US)", 0)
					: ZSTR_INIT_LITERAL("Conversion Error: Could not convert Timestamp(MS) to Timestamp(US)", 0);
				return FAILURE;
			}
		}
		pdo_duckdb_stmt_alloc_converted_row(S);
		if (pdo_duckdb_value_render(vector, S->cur, S->chunk_size,
				&S->row_canonical[c], error) == FAILURE) {
			return FAILURE;
		}
	}
	return SUCCESS;
}

static int pdo_duckdb_stmt_fetched_row(pdo_stmt_t *stmt)
{
	pdo_duckdb_stmt *S = (pdo_duckdb_stmt *)stmt->driver_data;
	zend_string *error = NULL;

	pdo_duckdb_stmt_clear_converted_row(S, false);
	S->row_native = S->native_structures && !stmt->dbh->stringify;
	if (S->variant_col_count && pdo_duckdb_stmt_row_has_variant(S)) {
#ifdef HAVE_DUCKDB_V2
		error = strpprintf(0, "DuckDB type id %d is not supported by this pdo_duckdb build;"
			" cast the value to VARCHAR in SQL", (int)pdo_duckdb_tls_probe_hit_type);
		goto failed;
#endif
	}
	if (S->chunk_has_extreme_timestamp && pdo_duckdb_stmt_render_timestamps(S, &error) == FAILURE) {
		goto failed;
	}
	/* Scalar columns are converted lazily by get_col(), except that native
	 * mode must also consider VARCHAR columns for the JSON type alias. */
	idx_t eager_count = (S->has_canonical_cols || (S->row_native && S->has_varchar_cols)) ? S->col_count : 0;
	if (S->row_native && eager_count && !S->col_native_types) {
		if (!S->col_native_classes) {
			S->col_native_classes = ecalloc(S->col_count, sizeof(*S->col_native_classes));
		}
		S->col_native_types = ecalloc(S->col_count, sizeof(*S->col_native_types));
	}
	for (idx_t c = 0; c < eager_count; c++) {
		if (PDO_DUCKDB_HAS_OOM()) goto failed;
		bool canonical = pdo_duckdb_type_needs_canonical_row(S->col_types[c]);
		bool native = false;
		if (S->row_native && S->col_native_classes[c] != PDO_DUCKDB_NATIVE_SCALAR
				&& !pdo_duckdb_stmt_column_has_scalar_binding(stmt, c)) {
			if (S->col_native_classes[c] == PDO_DUCKDB_NATIVE_UNKNOWN) {
				/* Inspect the type only at its first native, unbound fetch.
				 * Binding and stringify options can still change between rows. */
				if (pdo_duckdb_value_is_structured(S->col_logical_types[c], &native, &error) == FAILURE) {
					goto failed;
				}
				S->col_native_classes[c] = native ? PDO_DUCKDB_NATIVE_STRUCTURED : PDO_DUCKDB_NATIVE_SCALAR;
			} else {
				native = true;
			}
		}
		if (!canonical && !native) {
			continue;
		}
		pdo_duckdb_stmt_alloc_converted_row(S);
		duckdb_vector vector = duckdb_data_chunk_get_vector(S->chunk, c);
		uint64_t *validity = duckdb_vector_get_validity(vector);
		if (validity && !duckdb_validity_row_is_valid(validity, S->cur)) {
			ZVAL_NULL(&S->row_canonical[c]);
			if (native) { ZVAL_NULL(&S->row_values[c]); }
			continue;
		}
		if (S->col_types[c] == DUCKDB_TYPE_ENUM) {
			pdo_duckdb_col_aux *aux = pdo_duckdb_col_aux_for(S, c);
			if (aux && aux->is_enum && pdo_duckdb_cached_enum_to_zval(aux,
					duckdb_vector_get_data(vector), S->cur, &S->row_canonical[c])) {
				continue;
			}
		}
		if (canonical && !(S->col_nested_renderers[c]
				&& pdo_duckdb_fast_nested_col_to_string(vector, S->cur,
					S->col_nested_renderers[c], &S->row_canonical[c]))
				&& pdo_duckdb_value_render(vector, S->cur, S->chunk_size,
					&S->row_canonical[c], &error) == FAILURE) {
			goto failed;
		}
		if (native && pdo_duckdb_value_native_column(vector, S->cur, S->chunk_size,
				&S->col_native_types[c], &S->row_values[c], &error) == FAILURE) {
			goto failed;
		}
	}
	if (PDO_DUCKDB_HAS_OOM()) goto failed;
	return 1;

failed:
	if (PDO_DUCKDB_HAS_OOM()) {
		if (error) { zend_string_release(error); }
		pdo_duckdb_stmt_clear_converted_row(S, false);
		return 0;
	}
	zend_try {
		pdo_duckdb_error_stmt_code(stmt, PDO_DUCKDB_ERRCODE_STREAMING,
			error ? ZSTR_VAL(error) : "Unable to convert DuckDB row");
	} zend_catch {
		if (error) { zend_string_release(error); }
		zend_bailout();
	} zend_end_try();
	if (error) { zend_string_release(error); }
	pdo_duckdb_stmt_clear_converted_row(S, false);
	/* PHP < 8.5 fetchAll() only reports a failure of its first row, so a
	 * later rejected row would end the result silently. Throwing runs no
	 * userland and nothing is mid-row yet; warning mode is left to PDO core,
	 * which reports it once the fetch has unwound. */
	if (stmt->dbh->error_mode == PDO_ERRMODE_EXCEPTION) {
		pdo_handle_error(stmt->dbh, stmt);
	}
	return 0;
}

static int pdo_duckdb_stmt_fetch(pdo_stmt_t *stmt,
	enum pdo_fetch_orientation ori, zend_long offset)
{
	pdo_duckdb_stmt *S = (pdo_duckdb_stmt *)stmt->driver_data;

	if (!S->has_result || S->done) {
		return 0;
	}
	if (ori != PDO_FETCH_ORI_NEXT) {
		pdo_duckdb_error_stmt(stmt, "DuckDB PDO driver only supports forward-only cursors");
		return 0;
	}

	if (!S->started) {
		S->started = true;
	} else if (++S->cur < S->chunk_size) {
		return pdo_duckdb_stmt_fetched_row(stmt);
	}

	/* Unbuffered scans can open files during a chunk pull, and open_basedir may
	 * have tightened since execute. Rows served from a loaded chunk touch no
	 * filesystem, so checking per chunk is enough. */
	for (;;) {
		if (!pdo_duckdb_native_enter(S->H)) {
			pdo_duckdb_error_stmt_code(stmt, PDO_DUCKDB_ERRCODE_SANDBOX, pdo_duckdb_sandbox_error(S->H));
			pdo_duckdb_stmt_reset_result_full(stmt);
			S->done = true;
			return 0;
		}
		if (S->chunk) {
			pdo_duckdb_chunk_cache_invalidate(S->chunk);
			duckdb_destroy_data_chunk(&S->chunk);
			S->chunk = NULL;
		}
		if (S->bridge_result) {
			pdd_bridge_error error = {0};
			if (pdd_bridge_result_fetch(S->bridge_result, &S->chunk, &error) != PDD_BRIDGE_OK) {
				pdo_duckdb_instance_unlock(S->H);
				pdo_duckdb_stmt_reset_result_full(stmt);
				S->done = true;
				return pdo_duckdb_stmt_bridge_error(stmt, &error, PDO_DUCKDB_ERRCODE_STREAMING);
			}
		} else {
			S->chunk = duckdb_fetch_chunk(S->result);
		}
		if (!S->chunk) {
			const char *err = S->bridge_result ? NULL : duckdb_result_error(&S->result);
			zend_string *error = NULL;

			if (err && *err) {
				error = pdo_duckdb_stmt_copy_error_locked(S, NULL, err);
			}
			pdo_duckdb_instance_unlock(S->H);
			if (error) {
				/* Release the native result (esp. unbuffered streams) so the
				 * connection is not pinned until a later re-execute/dtor. */
				pdo_duckdb_error_stmt_code(stmt, PDO_DUCKDB_ERRCODE_STREAMING, ZSTR_VAL(error));
				zend_string_release(error);
				pdo_duckdb_stmt_reset_result_full(stmt);
				S->done = true;
				return 0;
			}
			S->done = true;
			return 0;
		}
		pdo_duckdb_instance_unlock(S->H);
		pdo_duckdb_chunk_cache_load(S);
		S->chunk_size = duckdb_data_chunk_get_size(S->chunk);
		S->cur = 0;
		S->chunk_has_extreme_timestamp = S->has_timestamp_cols && pdo_duckdb_chunk_has_extreme_timestamp(S);
		if (S->chunk_size > 0) {
			return pdo_duckdb_stmt_fetched_row(stmt);
		}
	}
}

static int pdo_duckdb_stmt_describe(pdo_stmt_t *stmt, int colno)
{
	pdo_duckdb_stmt *S = (pdo_duckdb_stmt *)stmt->driver_data;
	pdd_bridge_bytes column_name = {0};
	pdd_bridge_error error = {0};
	pdd_bridge_status status;

	if (!S->has_result || (idx_t)colno >= S->col_count) {
		return 0;
	}

	if (S->bridge_result) {
		duckdb_logical_type type = NULL;
		status = pdd_bridge_result_column(S->bridge_result, (idx_t)colno, &column_name, &type, &error);
		if (type) { duckdb_destroy_logical_type(&type); }
	} else {
		status = pdd_bridge_c_result_column_name(&S->result, (idx_t)colno, &column_name, &error);
	}
	if (status != PDD_BRIDGE_OK) {
		pdd_bridge_bytes_free(&column_name);
		return pdo_duckdb_stmt_bridge_error(stmt, &error, PDO_DUCKDB_ERRCODE_GENERAL);
	}
	zend_try {
		stmt->columns[colno].name = zend_string_init(column_name.data, column_name.length, 0);
		/* Older PDO core versions uppercase names only up to the first NUL. */
		if (stmt->dbh->desired_case == PDO_CASE_UPPER
				&& memchr(column_name.data, '\0', column_name.length)) {
			unsigned char *name = (unsigned char *)ZSTR_VAL(stmt->columns[colno].name);
			for (size_t i = 0; i < column_name.length; i++) {
				if (name[i] >= 'a' && name[i] <= 'z') {
					name[i] -= 'a' - 'A';
				}
			}
		}
	} zend_catch {
		pdd_bridge_bytes_free(&column_name);
		zend_bailout();
	} zend_end_try();
	pdd_bridge_bytes_free(&column_name);
	stmt->columns[colno].maxlen = SIZE_MAX;
	stmt->columns[colno].precision = 0;

	/* PDO core overwrites getColumnMeta()'s "precision" with col->precision, so a
	 * DECIMAL's total-digit width has to be reported here (scale is added in
	 * get_column_meta, where it survives). */
	if (S->col_types[colno] == DUCKDB_TYPE_DECIMAL) {
		stmt->columns[colno].precision = duckdb_decimal_width(S->col_logical_types[colno]);
	}

	return 1;
}

/* For types without a native PHP mapping, and integers that overflow
 * zend_long on 32-bit builds. */
static bool pdo_duckdb_col_to_string(duckdb_vector vec, idx_t row,
		duckdb_logical_type lt, zval *result)
{
	bool unsupported_variant = false;
	duckdb_value v = pdo_duckdb_cell_to_value_typed(
		vec, row, lt, false, &unsupported_variant);

	if (unsupported_variant) {
		duckdb_destroy_value(&v);
		ZVAL_NULL(result);
		return false;
	}
	/* duckdb_get_varchar() aborts the process on a NULL value, which is also
	 * what cell_to_value returns for unhandled types. */
	if (!v || duckdb_is_null_value(v)) {
		ZVAL_NULL(result);
	} else {
		char *s = duckdb_get_varchar(v);
		if (s) {
			ZVAL_STRING(result, s);
			duckdb_free(s);
		} else {
			ZVAL_NULL(result);
		}
	}
	duckdb_destroy_value(&v);
	return true;
}

static int pdo_duckdb_stmt_get_col(
		pdo_stmt_t *stmt, int colno, zval *result, enum pdo_param_type *type)
{
	pdo_duckdb_stmt *S = (pdo_duckdb_stmt *)stmt->driver_data;
	pdo_duckdb_chunk_cache *cc = &pdo_duckdb_tls_chunk_cache;
	duckdb_vector vec;
	duckdb_type tid;
	uint64_t *validity;
	void *data;
	idx_t row;

	if (!S->chunk || S->cur >= S->chunk_size) {
		return 0;
	}
	/* The chunk's column count matches the cache for anything DuckDB produces;
	 * bound by the cache anyway. */
	if ((idx_t)colno >= S->col_count) {
		return 0;
	}
	if ((idx_t)colno < S->row_value_count) {
		if (S->row_native && !stmt->dbh->stringify && !type && S->row_values
				&& !Z_ISUNDEF(S->row_values[colno])) {
			/* PDO's GC handler cannot traverse driver-private cached zvals. */
			if (Z_TYPE(S->row_values[colno]) == IS_OBJECT) {
				ZVAL_OBJ(result, zend_objects_clone_obj(Z_OBJ(S->row_values[colno])));
			} else {
				ZVAL_COPY(result, &S->row_values[colno]);
			}
			return 1;
		}
		if (S->row_canonical && !Z_ISUNDEF(S->row_canonical[colno])) {
			ZVAL_COPY(result, &S->row_canonical[colno]);
			return 1;
		}
	}
	/* A miss means another statement pulled a chunk since fetch(); refresh, and
	 * fall back to direct reads only if the cache is unavailable. */
	if (cc->chunk != S->chunk) {
		pdo_duckdb_chunk_cache_load(S);
	}
	if (cc->chunk == S->chunk) {
		if ((idx_t)colno >= cc->ncols) {
			return 0;
		}
		vec = cc->vecs[colno];
		validity = cc->validities[colno];
		data = cc->datas[colno];
	} else {
		if ((idx_t)colno >= duckdb_data_chunk_get_column_count(S->chunk)) {
			return 0;
		}
		vec = duckdb_data_chunk_get_vector(S->chunk, (idx_t)colno);
		validity = duckdb_vector_get_validity(vec);
		data = duckdb_vector_get_data(vec);
	}

	row = S->cur;
	tid = S->col_types[colno];

	if (validity && !duckdb_validity_row_is_valid(validity, row)) {
		ZVAL_NULL(result);
		return 1;
	}

	switch (tid) {
		case DUCKDB_TYPE_BOOLEAN:   ZVAL_LONG(result, ((bool *)data)[row] ? 1 : 0); return 1;
		case DUCKDB_TYPE_TINYINT:   ZVAL_LONG(result, ((int8_t *)data)[row]); return 1;
		case DUCKDB_TYPE_SMALLINT:  ZVAL_LONG(result, ((int16_t *)data)[row]); return 1;
		case DUCKDB_TYPE_INTEGER:   ZVAL_LONG(result, ((int32_t *)data)[row]); return 1;
		case DUCKDB_TYPE_UTINYINT:  ZVAL_LONG(result, ((uint8_t *)data)[row]); return 1;
		case DUCKDB_TYPE_USMALLINT: ZVAL_LONG(result, ((uint16_t *)data)[row]); return 1;
		case DUCKDB_TYPE_FLOAT:     ZVAL_DOUBLE(result, (double)((float *)data)[row]); return 1;
		case DUCKDB_TYPE_DOUBLE:    ZVAL_DOUBLE(result, ((double *)data)[row]); return 1;

		case DUCKDB_TYPE_BIGINT: {
			int64_t v = ((int64_t *)data)[row];
#if SIZEOF_ZEND_LONG < 8
			if (v < (int64_t)ZEND_LONG_MIN || v > (int64_t)ZEND_LONG_MAX) {
				(void)pdo_duckdb_col_to_string(vec, row, S->col_logical_types[colno], result);  /* preserve precision as string */
				return 1;
			}
#endif
			ZVAL_LONG(result, (zend_long)v);
			return 1;
		}
		case DUCKDB_TYPE_UINTEGER: {
			uint32_t v = ((uint32_t *)data)[row];
#if SIZEOF_ZEND_LONG < 8
			if (v > (uint32_t)ZEND_LONG_MAX) {
				(void)pdo_duckdb_col_to_string(vec, row, S->col_logical_types[colno], result);
				return 1;
			}
#endif
			ZVAL_LONG(result, (zend_long)v);
			return 1;
		}

		case DUCKDB_TYPE_VARCHAR:
		case DUCKDB_TYPE_BLOB: {
			duckdb_string_t s = ((duckdb_string_t *)data)[row];
			size_t len = duckdb_string_t_length(s);
			if (UNEXPECTED(len == 0)) {
				ZVAL_EMPTY_STRING(result);
			} else if (len >= 8 && len <= 64) {
				const char *bytes = duckdb_string_t_data(&s);
				zend_string **slot = &S->scalar_text_cache[((unsigned int)colno & 3) * 2];
				zend_string *previous = slot[0];
				zend_string *older = slot[1];

				if (previous && ZSTR_LEN(previous) == len
						&& memcmp(ZSTR_VAL(previous), bytes, len) == 0) {
					ZVAL_STR_COPY(result, previous);
				} else if (older && ZSTR_LEN(older) == len
						&& memcmp(ZSTR_VAL(older), bytes, len) == 0) {
					ZVAL_STR_COPY(result, older);
					slot[0] = older;
					slot[1] = previous;
				} else {
					ZVAL_STRINGL(result, bytes, len);
					if (!PDO_DUCKDB_HAS_OOM()) {
						if (older) {
							zend_string_release(older);
						}
						slot[1] = previous;
						slot[0] = zend_string_copy(Z_STR_P(result));
					}
				}
			} else {
				ZVAL_STRINGL(result, duckdb_string_t_data(&s), len);
			}
			return 1;
		}

		case DUCKDB_TYPE_VARIANT:
			/* Non-NULL VARIANT cells are supplied by the converted-row cache. */
			ZVAL_NULL(result);
			return 1;

		default: {
			pdo_duckdb_col_aux *aux = pdo_duckdb_col_aux_for(S, colno);

			/* Extended scalar and nested types are returned as their canonical
			 * DuckDB string form; common scalar formats use fast renderers first. */
			if (aux != NULL) {
				if (aux->is_decimal
						&& pdo_duckdb_cached_decimal_to_zval(aux, data, row, result)) {
					return 1;
				}
				if (aux->is_enum
						&& pdo_duckdb_cached_enum_to_zval(aux, data, row, result)) {
					return 1;
				}
			}
			if (S->col_nested_renderers[colno] &&
					pdo_duckdb_fast_nested_col_to_string(
						vec, row, S->col_nested_renderers[colno], result)) {
				return 1;
			}
			if (pdo_duckdb_fast_col_to_string(
					tid, S->col_logical_types[colno], data, row, result)) {
				return 1;
			}
			(void)pdo_duckdb_col_to_string(vec, row, S->col_logical_types[colno], result);
			return 1;
		}
	}
}

/* getColumnMeta() native_type: the real DuckDB type name. */
static const char *pdo_duckdb_type_name(duckdb_type t)
{
	switch (t) {
		case DUCKDB_TYPE_BOOLEAN:      return "BOOLEAN";
		case DUCKDB_TYPE_TINYINT:      return "TINYINT";
		case DUCKDB_TYPE_SMALLINT:     return "SMALLINT";
		case DUCKDB_TYPE_INTEGER:      return "INTEGER";
		case DUCKDB_TYPE_BIGINT:       return "BIGINT";
		case DUCKDB_TYPE_UTINYINT:     return "UTINYINT";
		case DUCKDB_TYPE_USMALLINT:    return "USMALLINT";
		case DUCKDB_TYPE_UINTEGER:     return "UINTEGER";
		case DUCKDB_TYPE_UBIGINT:      return "UBIGINT";
		case DUCKDB_TYPE_HUGEINT:      return "HUGEINT";
		case DUCKDB_TYPE_UHUGEINT:     return "UHUGEINT";
		case DUCKDB_TYPE_FLOAT:        return "FLOAT";
		case DUCKDB_TYPE_DOUBLE:       return "DOUBLE";
		case DUCKDB_TYPE_DECIMAL:      return "DECIMAL";
		case DUCKDB_TYPE_VARCHAR:      return "VARCHAR";
		case DUCKDB_TYPE_BLOB:         return "BLOB";
		case DUCKDB_TYPE_DATE:         return "DATE";
		case DUCKDB_TYPE_TIME:         return "TIME";
		case DUCKDB_TYPE_TIME_TZ:      return "TIME_TZ";
		case DUCKDB_TYPE_TIME_NS:      return "TIME_NS";
		case DUCKDB_TYPE_TIMESTAMP:    return "TIMESTAMP";
		case DUCKDB_TYPE_TIMESTAMP_S:  return "TIMESTAMP_S";
		case DUCKDB_TYPE_TIMESTAMP_MS: return "TIMESTAMP_MS";
		case DUCKDB_TYPE_TIMESTAMP_NS: return "TIMESTAMP_NS";
		case DUCKDB_TYPE_TIMESTAMP_TZ: return "TIMESTAMP_TZ";
#ifdef HAVE_DUCKDB_V2
		case DUCKDB_TYPE_TIMESTAMP_TZ_NS: return "TIMESTAMP_TZ_NS";
#endif
		case DUCKDB_TYPE_INTERVAL:     return "INTERVAL";
		case DUCKDB_TYPE_UUID:         return "UUID";
		case DUCKDB_TYPE_ENUM:         return "ENUM";
		case DUCKDB_TYPE_LIST:         return "LIST";
		case DUCKDB_TYPE_STRUCT:       return "STRUCT";
		case DUCKDB_TYPE_MAP:          return "MAP";
		case DUCKDB_TYPE_ARRAY:        return "ARRAY";
		case DUCKDB_TYPE_UNION:        return "UNION";
		case DUCKDB_TYPE_BIT:          return "BIT";
		case DUCKDB_TYPE_BIGNUM:       return "VARINT";
		case DUCKDB_TYPE_VARIANT:      return "VARIANT";
		case DUCKDB_TYPE_GEOMETRY:     return "GEOMETRY";
		case DUCKDB_TYPE_SQLNULL:      return "NULL";
		default:                       return "UNKNOWN";
	}
}

static int pdo_duckdb_stmt_col_meta(pdo_stmt_t *stmt, zend_long colno, zval *return_value)
{
	pdo_duckdb_stmt *S = (pdo_duckdb_stmt *)stmt->driver_data;
	duckdb_logical_type lt;
	duckdb_type tid;
	pdd_bridge_bytes declaration = {0};
	pdd_bridge_annotations annotations = {0};
	pdd_bridge_error error = {0};
	enum pdo_param_type pdo_type;

	if (!S->has_result || (idx_t)colno >= S->col_count) {
		return FAILURE;
	}

	lt = S->col_logical_types[colno];
	tid = S->col_types[colno];
	if (pdd_bridge_type_declaration(lt, &declaration, &error) != PDD_BRIDGE_OK
			|| pdd_bridge_type_annotations(lt, &annotations, &error) != PDD_BRIDGE_OK) {
		zend_try {
			pdo_duckdb_error_stmt(stmt, error.data ? error.data : "Unable to read DuckDB logical type");
		} zend_catch {
			pdd_bridge_bytes_free(&declaration);
			pdd_bridge_annotations_free(&annotations);
			pdd_bridge_error_free(&error);
			zend_bailout();
		} zend_end_try();
		pdd_bridge_bytes_free(&declaration);
		pdd_bridge_annotations_free(&annotations);
		pdd_bridge_error_free(&error);
		return FAILURE;
	}

	zend_try {
		array_init(return_value);
		zval *decl = zend_hash_str_add_empty_element(Z_ARRVAL_P(return_value),
			"duckdb:decl_type", sizeof("duckdb:decl_type") - 1);
#ifdef ZEND_HAS_OOM
		zend_string *text = zend_string_finit(declaration.data, declaration.length, false, true);
		if (text) ZVAL_STR(decl, text);
#else
		ZVAL_STRINGL(decl, declaration.data, declaration.length);
#endif
		if (!PDO_DUCKDB_HAS_OOM()) {
			zval *items = zend_hash_str_add_empty_element(Z_ARRVAL_P(return_value),
				"duckdb:type_annotations", sizeof("duckdb:type_annotations") - 1);
			array_init(items);
			for (idx_t i = 0; i < annotations.count && !PDO_DUCKDB_HAS_OOM(); i++) {
				const pdd_bridge_type_annotation *annotation = &annotations.entries[i];
				zval *entry = zend_hash_index_add_empty_element(Z_ARRVAL_P(items), (zend_ulong)i);
				array_init(entry);
				zval *path = zend_hash_str_add_empty_element(Z_ARRVAL_P(entry), "path", sizeof("path") - 1);
				array_init(path);
				for (idx_t j = 0; j < annotation->path_length && !PDO_DUCKDB_HAS_OOM(); j++) {
					add_next_index_long(path, (zend_long)annotation->path[j]);
				}
				if (!PDO_DUCKDB_HAS_OOM()) {
					add_assoc_stringl(entry, "collation", annotation->collation.data, annotation->collation.length);
				}
			}
		}
	} zend_catch {
		pdd_bridge_bytes_free(&declaration);
		pdd_bridge_annotations_free(&annotations);
		zend_bailout();
	} zend_end_try();
	pdd_bridge_bytes_free(&declaration);
	pdd_bridge_annotations_free(&annotations);
	if (PDO_DUCKDB_HAS_OOM()) goto oom;
	add_assoc_string(return_value, "native_type", (char *)pdo_duckdb_type_name(tid));

	switch (tid) {
		/* get_col returns BOOLEAN as PHP int 0/1. */
		case DUCKDB_TYPE_BOOLEAN:
		/* Mirror get_col: the widths it returns as a PHP int. UBIGINT/HUGEINT and
		 * wider come back as strings, so they stay PDO_PARAM_STR via the default. */
		case DUCKDB_TYPE_TINYINT:
		case DUCKDB_TYPE_SMALLINT:
		case DUCKDB_TYPE_INTEGER:
		case DUCKDB_TYPE_BIGINT:
		case DUCKDB_TYPE_UTINYINT:
		case DUCKDB_TYPE_USMALLINT:
		case DUCKDB_TYPE_UINTEGER:
			pdo_type = PDO_PARAM_INT;
			break;
		case DUCKDB_TYPE_BLOB:
			pdo_type = PDO_PARAM_LOB;
			break;
#ifdef HAVE_DUCKDB_V2
		/* DuckDB 2.0 lets the NULL type leave the binder (bare SELECT NULL). */
		case DUCKDB_TYPE_SQLNULL:
			pdo_type = PDO_PARAM_NULL;
			break;
#endif
		default:
			pdo_type = PDO_PARAM_STR;
			break;
	}
	add_assoc_long(return_value, "pdo_type", pdo_type);

	/* describe() reports width as "precision" because PDO core overwrites any
	 * "precision" set here. */
	if (tid == DUCKDB_TYPE_DECIMAL) {
		add_assoc_long(return_value, "scale", duckdb_decimal_scale(lt));
	}

	if (PDO_DUCKDB_HAS_OOM()) goto oom;
	return SUCCESS;

oom:
	zval_ptr_dtor(return_value);
	ZVAL_UNDEF(return_value);
	return FAILURE;
}

static int pdo_duckdb_stmt_bind_failure(pdo_stmt_t *stmt)
{
	pdo_duckdb_stmt *S = (pdo_duckdb_stmt *)stmt->driver_data;

	/* PDO dispatches EXEC_PRE before the driver executer. Invalidate the
	 * previous result here as well, or a failed bind round leaves its cursor,
	 * columns and rowCount readable until a later execute/closeCursor. */
	pdo_duckdb_stmt_reset_result_full(stmt);
	stmt->row_count = 0;
	S->binds_cleared = false;
	pdo_duckdb_stmt_clear_expanded_bindings(S);
	return 0;
}

static bool pdo_duckdb_stmt_is_executing(pdo_stmt_t *stmt)
{
	zend_execute_data *execute_data = EG(current_execute_data);

	/* NORMALIZE also runs inside standalone binds. Only the active internal
	 * execute() frame means a normalization failure invalidates the result. */
	return execute_data && execute_data->func
		&& execute_data->func->type == ZEND_INTERNAL_FUNCTION
		&& execute_data->func->common.scope
		&& zend_string_equals_literal(execute_data->func->common.scope->name, "PDOStatement")
		&& zend_string_equals_literal(execute_data->func->common.function_name, "execute")
		&& Z_TYPE(execute_data->This) == IS_OBJECT
		&& Z_OBJ(execute_data->This) == &stmt->std;
}

static void pdo_duckdb_stmt_store_binding(pdo_duckdb_stmt *S, size_t slot,
		zend_string *value, bool quote, bool blob)
{
	if (S->expanded_bindings[slot].value) {
		zend_string_release(S->expanded_bindings[slot].value);
	}
	S->expanded_bindings[slot] = (pdo_duckdb_sql_binding){value, quote, blob};
}

static duckdb_state pdo_duckdb_stmt_bind_null(pdo_duckdb_stmt *S, idx_t idx)
{
	duckdb_state state;
	size_t slot = pdo_duckdb_sql_binding_slot(S->sql_plan, (zend_ulong)(idx - 1));

	if (slot != SIZE_MAX) {
		pdo_duckdb_stmt_store_binding(S, slot, zend_string_init("NULL", sizeof("NULL") - 1, 0), false, false);
	}
	if (S->deferred_query) {
		return slot != SIZE_MAX ? DuckDBSuccess : DuckDBError;
	}
	pdo_duckdb_instance_lock(S->H);
	state = duckdb_bind_null(S->prepared, idx);
	pdo_duckdb_instance_unlock(S->H);
	return state;
}

static duckdb_state pdo_duckdb_stmt_bind_integer(pdo_duckdb_stmt *S, idx_t idx,
		int64_t value, bool boolean)
{
	duckdb_state state;
	size_t slot = pdo_duckdb_sql_binding_slot(S->sql_plan, (zend_ulong)(idx - 1));

	if (slot != SIZE_MAX) {
		pdo_duckdb_stmt_store_binding(S, slot, boolean
			? zend_string_init(value ? "TRUE" : "FALSE", value ? sizeof("TRUE") - 1 : sizeof("FALSE") - 1, 0)
			: strpprintf(0, "CAST(%" PRId64 " AS BIGINT)", value), false, false);
	}
	if (S->deferred_query) {
		return slot != SIZE_MAX ? DuckDBSuccess : DuckDBError;
	}
	pdo_duckdb_instance_lock(S->H);
	state = boolean ? duckdb_bind_boolean(S->prepared, idx, value != 0)
		: duckdb_bind_int64(S->prepared, idx, value);
	pdo_duckdb_instance_unlock(S->H);
	return state;
}

static duckdb_state pdo_duckdb_stmt_bind_bytes(pdo_duckdb_stmt *S, idx_t idx,
		zend_string *value, bool blob)
{
	duckdb_state state;
	size_t slot = pdo_duckdb_sql_binding_slot(S->sql_plan, (zend_ulong)(idx - 1));

	if (slot != SIZE_MAX) {
		pdo_duckdb_stmt_store_binding(S, slot, zend_string_copy(value), true, blob);
	}
	if (S->deferred_query) {
		return slot != SIZE_MAX ? DuckDBSuccess : DuckDBError;
	}
	pdo_duckdb_instance_lock(S->H);
	state = blob ? duckdb_bind_blob(S->prepared, idx, ZSTR_VAL(value), (idx_t)ZSTR_LEN(value))
		: duckdb_bind_varchar_length(S->prepared, idx, ZSTR_VAL(value), (idx_t)ZSTR_LEN(value));
	pdo_duckdb_instance_unlock(S->H);
	return state;
}

static int pdo_duckdb_stmt_param_hook(pdo_stmt_t *stmt, struct pdo_bound_param_data *param,
		enum pdo_param_event event_type)
{
	pdo_duckdb_stmt *S = (pdo_duckdb_stmt *)stmt->driver_data;
	zval *parameter;
	idx_t idx;

	if (!param->is_param) {
		return 1;
	}

	if (event_type == PDO_PARAM_EVT_NORMALIZE) {
		if (param->name) {
			zval *index = zend_hash_find(&S->sql_plan->names, param->name);
			if (!index) {
				pdo_duckdb_error_stmt(stmt, "parameter was not defined");
				return pdo_duckdb_stmt_is_executing(stmt)
					? pdo_duckdb_stmt_bind_failure(stmt) : 0;
			}
			param->paramno = Z_LVAL_P(index);
		}
		return 1;
	}

	if (event_type != PDO_PARAM_EVT_EXEC_PRE) {
		return 1;
	}

	if (param->paramno < 0) {
		pdo_duckdb_error_stmt(stmt, "Cannot bind a parameter without a position");
		return pdo_duckdb_stmt_bind_failure(stmt);
	}

	/* DuckDB keeps bindings across executes; an omitted param would reuse a
	 * stale value. */
	if (!S->binds_cleared) {
		pdo_duckdb_stmt_clear_expanded_bindings(S);
		if (S->prepared) {
			pdo_duckdb_instance_lock(S->H);
			duckdb_clear_bindings(S->prepared);
			pdo_duckdb_instance_unlock(S->H);
		}
		S->binds_cleared = true;
	}

	/* paramno is in [0, ZEND_LONG_MAX] here; widen before the increment so
	 * ZEND_LONG_MAX maps to an index DuckDB rejects instead of overflowing. */
	idx = (idx_t)param->paramno + 1;

	if (Z_ISREF(param->parameter)) {
		parameter = Z_REFVAL(param->parameter);
	} else {
		parameter = &param->parameter;
	}

	/* try_convert_to_string / stream_read / convert_to_long can re-enter
	 * PDOStatement::execute(), which frees stmt->bound_params (including
	 * `param`) under this frame. Never write back through `parameter`. */
	{
		HashTable *bound_at_start = stmt->bound_params;
		zval tmp;
		int bind_ok = 0;

		ZVAL_COPY(&tmp, parameter);
		parameter = &tmp;

		switch (PDO_PARAM_TYPE(param->param_type)) {
			case PDO_PARAM_STMT:
				pdo_duckdb_error_stmt(stmt, "PDO_PARAM_STMT is not supported");
				break;

			case PDO_PARAM_NULL:
				if (pdo_duckdb_stmt_bind_null(S, idx) == DuckDBSuccess) {
					bind_ok = 1;
				} else {
					pdo_duckdb_error_stmt(stmt, "Failed to bind NULL parameter");
				}
				break;

			case PDO_PARAM_INT:
			case PDO_PARAM_BOOL:
				if (Z_TYPE_P(parameter) == IS_NULL) {
					if (pdo_duckdb_stmt_bind_null(S, idx) == DuckDBSuccess) {
						bind_ok = 1;
					}
				} else if (PDO_PARAM_TYPE(param->param_type) == PDO_PARAM_BOOL) {
					bool v = zend_is_true(parameter);
					if (stmt->bound_params == bound_at_start && !EG(exception)
							&& pdo_duckdb_stmt_bind_integer(S, idx, v, true) == DuckDBSuccess) {
						bind_ok = 1;
					}
				} else {
					convert_to_long(parameter);
					if (stmt->bound_params == bound_at_start && !EG(exception)
							&& pdo_duckdb_stmt_bind_integer(S, idx, (int64_t)Z_LVAL_P(parameter), false) == DuckDBSuccess) {
						bind_ok = 1;
					}
				}
				if (!bind_ok && !EG(exception)) {
					pdo_duckdb_error_stmt(stmt, "Failed to bind integer parameter");
				}
				break;
			case PDO_PARAM_LOB:
				if (Z_TYPE_P(parameter) == IS_RESOURCE) {
					php_stream *stm = NULL;
					zend_string *mem;

					php_stream_from_zval_no_verify(stm, parameter);
					if (!stm) {
						pdo_raise_impl_error(stmt->dbh, stmt, "HY105", "Expected a stream resource");
						break;
					}
					/* Seekable streams report their size without reading;
					 * otherwise the bounded copy below stops just past the cap. */
					{
						php_stream_statbuf ssb;

						memset(&ssb, 0, sizeof(ssb));
						if (php_stream_stat(stm, &ssb) == 0 && ssb.sb.st_size > 0
								&& (uint64_t)ssb.sb.st_size > (uint64_t)PDO_DUCKDB_LOB_MAX_BYTES) {
							pdo_duckdb_error_stmt(stmt, "LOB stream exceeds maximum size of 64MB");
							break;
						}
					}
					mem = php_stream_copy_to_mem(stm, PDO_DUCKDB_LOB_MAX_BYTES + 1, 0);
					if (stmt->bound_params != bound_at_start || EG(exception)) {
						if (mem) {
							zend_string_release(mem);
						}
						break;
					}
				if (!mem) {
					/* An exhausted non-seekable stream reads zero bytes: bind
					 * the empty remainder rather than failing the re-execute.
					 * A fresh stream that yields nothing and is not at EOF is
					 * a genuine read failure. */
					if (php_stream_eof(stm)) {
						mem = ZSTR_EMPTY_ALLOC();
					} else {
						pdo_duckdb_error_stmt(stmt, "Failed to read LOB stream");
						break;
					}
				}
					if (ZSTR_LEN(mem) > PDO_DUCKDB_LOB_MAX_BYTES) {
						zend_string_release(mem);
						pdo_duckdb_error_stmt(stmt, "LOB stream exceeds maximum size of 64MB");
						break;
					}
				/* Best-effort rewind for the next re-execute. User-space
				 * wrappers without stream_seek warn from their seek handler,
				 * and PHP 8.4 exports no silence API, so mute via
				 * EG(error_reporting). */
				if (!(stm->flags & PHP_STREAM_FLAG_NO_SEEK) && stm->ops->seek) {
					zend_long orig_reporting = EG(error_reporting);
					EG(error_reporting) = 0;
					php_stream_seek(stm, 0, SEEK_SET);
					EG(error_reporting) = orig_reporting;
				}
					if (stmt->bound_params != bound_at_start || EG(exception)) {
						zend_string_release(mem);
						break;
					}
					if (pdo_duckdb_stmt_bind_bytes(S, idx, mem, true) == DuckDBSuccess) {
						bind_ok = 1;
					} else {
						pdo_duckdb_error_stmt(stmt, "Failed to bind blob parameter");
					}
					zend_string_release(mem);
				} else if (Z_TYPE_P(parameter) == IS_NULL) {
					if (pdo_duckdb_stmt_bind_null(S, idx) == DuckDBSuccess) {
						bind_ok = 1;
					} else {
						pdo_duckdb_error_stmt(stmt, "Failed to bind NULL parameter");
					}
				} else if (try_convert_to_string(parameter) && !EG(exception)
						&& stmt->bound_params == bound_at_start) {
					if (pdo_duckdb_stmt_bind_bytes(S, idx, Z_STR_P(parameter), true) == DuckDBSuccess) {
						bind_ok = 1;
					} else {
						pdo_duckdb_error_stmt(stmt, "Failed to bind blob parameter");
					}
				}
				break;

			case PDO_PARAM_STR:
			default:
				if (Z_TYPE_P(parameter) == IS_NULL) {
					if (pdo_duckdb_stmt_bind_null(S, idx) == DuckDBSuccess) {
						bind_ok = 1;
					}
				} else if (try_convert_to_string(parameter) && !EG(exception)
						&& stmt->bound_params == bound_at_start) {
					if (pdo_duckdb_stmt_bind_bytes(S, idx, Z_STR_P(parameter), false) == DuckDBSuccess) {
						bind_ok = 1;
					}
				}
				if (!bind_ok && !EG(exception)) {
					pdo_duckdb_error_stmt(stmt, "Failed to bind string parameter");
				}
				break;
		}

		zval_ptr_dtor(&tmp);
		return bind_ok ? 1 : pdo_duckdb_stmt_bind_failure(stmt);
	}
}

static int pdo_duckdb_stmt_set_attribute(pdo_stmt_t *stmt, zend_long attr, zval *value)
{
	if (attr == PDO_DUCKDB_ATTR_NATIVE_STRUCTURES) {
		bool enabled = value && zend_is_true(value);
		if (EG(exception)) { return 0; }
		((pdo_duckdb_stmt *)stmt->driver_data)->native_structures = enabled;
		return 1;
	}
	pdo_raise_impl_error(stmt->dbh, stmt, "IM001", "DuckDB does not support setting that statement attribute");
	return 0;
}

static int pdo_duckdb_stmt_get_attribute(pdo_stmt_t *stmt, zend_long attr, zval *value)
{
	if (attr != PDO_DUCKDB_ATTR_NATIVE_STRUCTURES) { return 0; }
	ZVAL_BOOL(value, ((pdo_duckdb_stmt *)stmt->driver_data)->native_structures);
	return 1;
}

static int pdo_duckdb_stmt_cursor_closer(pdo_stmt_t *stmt)
{
	pdo_duckdb_stmt_reset_result_full(stmt);
	return 1;
}

const struct pdo_stmt_methods duckdb_stmt_methods = {
	.dtor = pdo_duckdb_stmt_dtor,
	.executer = pdo_duckdb_stmt_execute,
	.fetcher = pdo_duckdb_stmt_fetch,
	.describer = pdo_duckdb_stmt_describe,
	.get_col = pdo_duckdb_stmt_get_col,
	.param_hook = pdo_duckdb_stmt_param_hook,
	.get_column_meta = pdo_duckdb_stmt_col_meta,
	.set_attribute = pdo_duckdb_stmt_set_attribute,
	.get_attribute = pdo_duckdb_stmt_get_attribute,
	.cursor_closer = pdo_duckdb_stmt_cursor_closer,
};
