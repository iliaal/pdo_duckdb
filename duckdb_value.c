#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "duckdb_value.h"
#include "pdo_duckdb_bridge_types.h"
#include "pdo_duckdb_bridge_variant.h"
#include "ext/json/php_json.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define PDO_DUCKDB_VALUE_DEPTH 128

typedef struct {
	duckdb_logical_type type;
	duckdb_value scalar;
	pdd_bridge_value *value;
	pdd_bridge_variant *variant;
	pdd_bridge_bytes bytes[2];
	zval item, key, entry, payload;
} pdo_duckdb_value_frame;

typedef struct {
	pdd_bridge_error error;
	const char *message;
	/* Frames below this index are initialized. pdo_duckdb_value_depth() raises it,
	 * so a shallow value does not pay for zeroing 128 frames. */
	unsigned frame_count;
	pdo_duckdb_value_frame frames[PDO_DUCKDB_VALUE_DEPTH];
} pdo_duckdb_value_context;

typedef struct {
	const char *data;
	size_t length;
	size_t position;
} pdo_duckdb_json_input;

static bool pdo_duckdb_value_has_oom(void)
{
#ifdef ZEND_HAS_OOM
	return ZEND_HAS_OOM();
#else
	return false;
#endif
}

static zend_string *pdo_duckdb_value_string_init(const char *data, size_t length)
{
	if (pdo_duckdb_value_has_oom()) return NULL;
#ifdef ZEND_HAS_OOM
	return zend_string_finit(data, length, false, true);
#else
	return zend_string_init(data, length, 0);
#endif
}

static zend_result pdo_duckdb_value_set_string(zval *out, const char *data, size_t length)
{
	zend_string *value = pdo_duckdb_value_string_init(data, length);
	if (!value) return FAILURE;
	ZVAL_STR(out, value);
	return SUCCESS;
}

static void pdo_duckdb_value_frame_clear(pdo_duckdb_value_frame *frame)
{
	if (frame->type) duckdb_destroy_logical_type(&frame->type);
	if (frame->scalar) duckdb_destroy_value(&frame->scalar);
	pdd_bridge_value_destroy(&frame->value);
	pdd_bridge_variant_destroy(&frame->variant);
	pdd_bridge_bytes_free(&frame->bytes[0]);
	pdd_bridge_bytes_free(&frame->bytes[1]);
	if (!Z_ISUNDEF(frame->item)) zval_ptr_dtor(&frame->item);
	if (!Z_ISUNDEF(frame->key)) zval_ptr_dtor(&frame->key);
	if (!Z_ISUNDEF(frame->entry)) zval_ptr_dtor(&frame->entry);
	if (!Z_ISUNDEF(frame->payload)) zval_ptr_dtor(&frame->payload);
	memset(frame, 0, sizeof(*frame));
}

static void pdo_duckdb_value_context_clear(pdo_duckdb_value_context *context)
{
	for (unsigned i = 0; i < context->frame_count; i++) {
		pdo_duckdb_value_frame_clear(&context->frames[i]);
	}
	pdd_bridge_error_free(&context->error);
}

static zend_result pdo_duckdb_value_fail(pdo_duckdb_value_context *context, const char *message)
{
	context->message = message;
	return FAILURE;
}

static zend_result pdo_duckdb_value_depth(pdo_duckdb_value_context *context, unsigned depth)
{
	if (pdo_duckdb_value_has_oom()) return FAILURE;
	if (depth >= PDO_DUCKDB_VALUE_DEPTH) {
		return pdo_duckdb_value_fail(context, "DuckDB value exceeds the maximum nesting depth (128)");
	}
	while (context->frame_count <= depth) {
		memset(&context->frames[context->frame_count++], 0, sizeof(context->frames[0]));
	}
	return SUCCESS;
}

static zend_result pdo_duckdb_value_count(pdo_duckdb_value_context *context, idx_t count)
{
	return count <= HT_MAX_SIZE ? SUCCESS :
		pdo_duckdb_value_fail(context, "DuckDB collection exceeds PHP's array size limit");
}

static void pdo_duckdb_value_hash_insert(HashTable *table, const char *name, size_t length, zval *value)
{
	/* Borrow PHP's known interned keys for common structured-value fields.
	 * Allocate other keys before insertion to keep arrays destroyable after OOM. */
	if (pdo_duckdb_value_has_oom()) return;
	zend_string *key;
	if (length == sizeof("key") - 1 && memcmp(name, "key", length) == 0) {
		key = ZSTR_KNOWN(ZEND_STR_KEY);
	} else if (length == sizeof("value") - 1 && memcmp(name, "value", length) == 0) {
		key = ZSTR_KNOWN(ZEND_STR_VALUE);
	} else if (length == sizeof("type") - 1 && memcmp(name, "type", length) == 0) {
		key = ZSTR_KNOWN(ZEND_STR_TYPE);
	} else {
		key = pdo_duckdb_value_string_init(name, length);
	}
	if (!key) return;
	bool inserted = true;
	zend_try {
#ifdef ZEND_HAS_OOM
		inserted = zend_symtable_fupdate(table, key, value) != HASH_NOMEM;
#else
		zend_symtable_update(table, key, value);
#endif
	} zend_catch {
		zend_string_release(key);
		zend_bailout();
	} zend_end_try();
	zend_string_release(key);
	if (inserted) ZVAL_UNDEF(value);
}

static void pdo_duckdb_value_insert(zval *array, const char *name, size_t length, zval *value)
{
	pdo_duckdb_value_hash_insert(Z_ARRVAL_P(array), name, length, value);
}

static void pdo_duckdb_value_insert_string(zval *array, const char *name, size_t name_length,
		const char *data, size_t length)
{
	zval value;
	if (pdo_duckdb_value_set_string(&value, data, length) == FAILURE) return;
	zend_try {
		pdo_duckdb_value_insert(array, name, name_length, &value);
	} zend_catch {
		zval_ptr_dtor(&value);
		zend_bailout();
	} zend_end_try();
	if (!Z_ISUNDEF(value)) zval_ptr_dtor(&value);
}

static void pdo_duckdb_value_append(zval *array, zval *value)
{
	if (pdo_duckdb_value_has_oom()) return;
#ifdef ZEND_HAS_OOM
	if (zend_hash_next_index_finsert(Z_ARRVAL_P(array), value) == HASH_NOMEM) return;
#else
	zend_hash_next_index_insert(Z_ARRVAL_P(array), value);
#endif
	ZVAL_UNDEF(value);
}

static void pdo_duckdb_value_tag(zval *out, const char *type, size_t length)
{
	array_init_size(out, 2);
	pdo_duckdb_value_insert_string(out, "type", sizeof("type") - 1, type, length);
}

static zend_result pdo_duckdb_value_string(pdo_duckdb_value_context *context,
		pdo_duckdb_value_frame *frame, zval *out)
{
	bool is_null;
	if (pdd_bridge_value_render_pdo(frame->value, NULL, &frame->bytes[1], &is_null,
			&context->error) != PDD_BRIDGE_OK) return FAILURE;
	if (is_null) {
		ZVAL_NULL(out);
	} else {
		return pdo_duckdb_value_set_string(out, frame->bytes[1].data, frame->bytes[1].length);
	}
	return SUCCESS;
}

static zend_result pdo_duckdb_value_geometry(pdo_duckdb_value_context *context,
		const unsigned char *data, size_t length, zval *out)
{
	if (length > ZSTR_MAX_LEN / 2) return pdo_duckdb_value_fail(context, "DuckDB geometry exceeds PHP's string size limit");
	if (pdo_duckdb_value_has_oom()) return FAILURE;
#ifdef ZEND_HAS_OOM
	zend_string *text = zend_string_falloc(length * 2, false, true);
	if (!text) return FAILURE;
#else
	zend_string *text = zend_string_alloc(length * 2, 0);
#endif
	ZVAL_STR(out, text);
	static const char hex[] = "0123456789ABCDEF";
	for (size_t i = 0; i < length; i++) {
		ZSTR_VAL(text)[i * 2] = hex[data[i] >> 4];
		ZSTR_VAL(text)[i * 2 + 1] = hex[data[i] & 15];
	}
	ZSTR_VAL(text)[length * 2] = '\0';
	return SUCCESS;
}

static zend_result pdo_duckdb_value_scalar(pdo_duckdb_value_context *context,
		pdo_duckdb_value_frame *frame, duckdb_type type, zval *out)
{
	switch (type) {
		case DUCKDB_TYPE_BOOLEAN:
			ZVAL_LONG(out, duckdb_get_bool(frame->scalar) ? 1 : 0);
			return SUCCESS;
		case DUCKDB_TYPE_TINYINT:
		case DUCKDB_TYPE_SMALLINT:
		case DUCKDB_TYPE_INTEGER:
		case DUCKDB_TYPE_BIGINT:
		case DUCKDB_TYPE_UTINYINT:
		case DUCKDB_TYPE_USMALLINT:
		case DUCKDB_TYPE_UINTEGER: {
			int64_t value = duckdb_get_int64(frame->scalar);
			if (value < ZEND_LONG_MIN || value > ZEND_LONG_MAX) {
				return pdo_duckdb_value_string(context, frame, out);
			}
			ZVAL_LONG(out, (zend_long)value);
			return SUCCESS;
		}
		case DUCKDB_TYPE_FLOAT:
			ZVAL_DOUBLE(out, (double)duckdb_get_float(frame->scalar));
			return SUCCESS;
		case DUCKDB_TYPE_DOUBLE:
			ZVAL_DOUBLE(out, duckdb_get_double(frame->scalar));
			return SUCCESS;
		case DUCKDB_TYPE_VARCHAR:
		case DUCKDB_TYPE_BLOB:
			if (pdd_bridge_value_string(frame->value, &frame->bytes[1], &context->error) != PDD_BRIDGE_OK) return FAILURE;
			return pdo_duckdb_value_set_string(out, frame->bytes[1].data, frame->bytes[1].length);
		case DUCKDB_TYPE_GEOMETRY:
			if (pdd_bridge_value_string(frame->value, &frame->bytes[1], &context->error) != PDD_BRIDGE_OK) return FAILURE;
			return pdo_duckdb_value_geometry(context, (const unsigned char *)frame->bytes[1].data, frame->bytes[1].length, out);
		case DUCKDB_TYPE_UBIGINT:
		case DUCKDB_TYPE_HUGEINT:
		case DUCKDB_TYPE_UHUGEINT:
		case DUCKDB_TYPE_DECIMAL:
		case DUCKDB_TYPE_DATE:
		case DUCKDB_TYPE_TIME:
		case DUCKDB_TYPE_TIME_NS:
		case DUCKDB_TYPE_TIME_TZ:
		case DUCKDB_TYPE_TIMESTAMP:
		case DUCKDB_TYPE_TIMESTAMP_S:
		case DUCKDB_TYPE_TIMESTAMP_MS:
		case DUCKDB_TYPE_TIMESTAMP_NS:
		case DUCKDB_TYPE_TIMESTAMP_TZ:
#ifdef HAVE_DUCKDB_V2
		case DUCKDB_TYPE_TIMESTAMP_TZ_NS:
#endif
		case DUCKDB_TYPE_INTERVAL:
		case DUCKDB_TYPE_UUID:
		case DUCKDB_TYPE_ENUM:
		case DUCKDB_TYPE_BIT:
		case DUCKDB_TYPE_BIGNUM:
			return pdo_duckdb_value_string(context, frame, out);
		default:
			return pdo_duckdb_value_fail(context, "DuckDB scalar type is not supported by this pdo_duckdb build");
	}
}

static void pdo_duckdb_json_space(pdo_duckdb_json_input *input)
{
	while (input->position < input->length) {
		char c = input->data[input->position];
		if (c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
		input->position++;
	}
}

static zend_result pdo_duckdb_json_string(pdo_duckdb_value_context *context,
		pdo_duckdb_json_input *input, zval *out)
{
	size_t start = input->position++;
	while (input->position < input->length) {
		char c = input->data[input->position++];
		if (c == '\\') {
			if (input->position == input->length) break;
			input->position++;
		} else if (c == '"') {
			/* PHP's JSON scanner requires a NUL sentinel after this token. */
			zend_string *token = pdo_duckdb_value_string_init(input->data + start, input->position - start);
			if (!token) return FAILURE;
			zend_result status;
			zend_try {
				status = php_json_decode_ex(out, ZSTR_VAL(token), ZSTR_LEN(token), 0, 2);
			} zend_catch {
				zend_string_release(token);
				zend_bailout();
			} zend_end_try();
			zend_string_release(token);
			if (status == SUCCESS && Z_TYPE_P(out) == IS_STRING) return SUCCESS;
			return pdo_duckdb_value_fail(context, "DuckDB JSON contains an invalid string");
		}
	}
	return pdo_duckdb_value_fail(context, "DuckDB JSON contains an unterminated string");
}

static bool pdo_duckdb_json_digit(char c)
{
	return c >= '0' && c <= '9';
}

static bool pdo_duckdb_json_word(const pdo_duckdb_json_input *input, const char *word, size_t length)
{
	if (length > input->length - input->position) return false;
	for (size_t i = 0; i < length; i++) {
		if (((unsigned char)input->data[input->position + i] | 0x20) != (unsigned char)word[i]) return false;
	}
	return true;
}

static zend_result pdo_duckdb_json_number(pdo_duckdb_value_context *context,
		pdo_duckdb_json_input *input, zval *out)
{
	size_t start = input->position;
	if (input->data[input->position] == '-') input->position++;
	if (input->position == input->length) goto invalid;
	if (pdo_duckdb_json_word(input, "nan", sizeof("nan") - 1)) {
		input->position += sizeof("nan") - 1;
		goto parsed;
	}
	if (pdo_duckdb_json_word(input, "infinity", sizeof("infinity") - 1)) {
		input->position += sizeof("infinity") - 1;
		goto parsed;
	}
	if (pdo_duckdb_json_word(input, "inf", sizeof("inf") - 1)) {
		input->position += sizeof("inf") - 1;
		goto parsed;
	}
	if (input->data[input->position] == '0') {
		input->position++;
	} else {
		if (input->data[input->position] < '1' || input->data[input->position] > '9') goto invalid;
		do { input->position++; } while (input->position < input->length && pdo_duckdb_json_digit(input->data[input->position]));
	}
	if (input->position < input->length && input->data[input->position] == '.') {
		input->position++;
		if (input->position == input->length || !pdo_duckdb_json_digit(input->data[input->position])) goto invalid;
		do { input->position++; } while (input->position < input->length && pdo_duckdb_json_digit(input->data[input->position]));
	}
	if (input->position < input->length && (input->data[input->position] == 'e' || input->data[input->position] == 'E')) {
		input->position++;
		if (input->position < input->length && (input->data[input->position] == '+' || input->data[input->position] == '-')) input->position++;
		if (input->position == input->length || !pdo_duckdb_json_digit(input->data[input->position])) goto invalid;
		do { input->position++; } while (input->position < input->length && pdo_duckdb_json_digit(input->data[input->position]));
	}
parsed:
	pdo_duckdb_value_tag(out, "number", sizeof("number") - 1);
	pdo_duckdb_value_insert_string(out, "value", sizeof("value") - 1, input->data + start, input->position - start);
	return SUCCESS;
invalid:
	return pdo_duckdb_value_fail(context, "DuckDB JSON contains an invalid number");
}

static zend_result pdo_duckdb_json_node(pdo_duckdb_value_context *context,
		pdo_duckdb_json_input *input, unsigned depth, zval *out);

static zend_result pdo_duckdb_json_node_impl(pdo_duckdb_value_context *context,
		pdo_duckdb_json_input *input, unsigned depth, zval *out)
{
	pdo_duckdb_value_frame *frame = &context->frames[depth];
	pdo_duckdb_json_space(input);
	if (input->position == input->length) return pdo_duckdb_value_fail(context, "DuckDB JSON ends before its value");
	char c = input->data[input->position];
	if (c == '"') return pdo_duckdb_json_string(context, input, out);
	if (c == '-' || pdo_duckdb_json_digit(c) || pdo_duckdb_json_word(input, "nan", sizeof("nan") - 1)
			|| pdo_duckdb_json_word(input, "inf", sizeof("inf") - 1)) {
		return pdo_duckdb_json_number(context, input, out);
	}
	if (c == '[' || c == '{') {
		bool object = c == '{';
		char end = object ? '}' : ']';
		input->position++;
		array_init(&frame->payload);
		pdo_duckdb_json_space(input);
		if (input->position < input->length && input->data[input->position] == end) {
			input->position++;
		} else {
			for (;;) {
				if (zend_hash_num_elements(Z_ARRVAL(frame->payload)) == HT_MAX_SIZE) {
					return pdo_duckdb_value_fail(context, "DuckDB JSON exceeds PHP's array size limit");
				}
				if (object) {
					pdo_duckdb_json_space(input);
					if (input->position == input->length || input->data[input->position] != '"') goto invalid;
					if (pdo_duckdb_json_string(context, input, &frame->key) == FAILURE) return FAILURE;
					pdo_duckdb_json_space(input);
					if (input->position == input->length || input->data[input->position++] != ':') goto invalid;
				}
				if (pdo_duckdb_json_node(context, input, depth + 1, &frame->item) == FAILURE) return FAILURE;
				if (object) {
					array_init_size(&frame->entry, 2);
					pdo_duckdb_value_insert(&frame->entry, "key", sizeof("key") - 1, &frame->key);
					pdo_duckdb_value_insert(&frame->entry, "value", sizeof("value") - 1, &frame->item);
					pdo_duckdb_value_append(&frame->payload, &frame->entry);
				} else {
					pdo_duckdb_value_append(&frame->payload, &frame->item);
				}
				pdo_duckdb_json_space(input);
				if (input->position == input->length) goto invalid;
				c = input->data[input->position++];
				if (c == end) break;
				if (c != ',') goto invalid;
			}
		}
		if (object) {
			pdo_duckdb_value_tag(out, "object", sizeof("object") - 1);
			pdo_duckdb_value_insert(out, "value", sizeof("value") - 1, &frame->payload);
		} else {
			ZVAL_COPY_VALUE(out, &frame->payload);
			ZVAL_UNDEF(&frame->payload);
		}
		return SUCCESS;
	}
	if (input->length - input->position >= 4 && memcmp(input->data + input->position, "null", 4) == 0) {
		input->position += 4;
		ZVAL_NULL(out);
		return SUCCESS;
	}
	if (input->length - input->position >= 4 && memcmp(input->data + input->position, "true", 4) == 0) {
		input->position += 4;
		ZVAL_TRUE(out);
		return SUCCESS;
	}
	if (input->length - input->position >= 5 && memcmp(input->data + input->position, "false", 5) == 0) {
		input->position += 5;
		ZVAL_FALSE(out);
		return SUCCESS;
	}
invalid:
	return pdo_duckdb_value_fail(context, "DuckDB JSON contains invalid syntax");
}

static zend_result pdo_duckdb_json_node(pdo_duckdb_value_context *context,
		pdo_duckdb_json_input *input, unsigned depth, zval *out)
{
	if (pdo_duckdb_value_depth(context, depth) == FAILURE) return FAILURE;
	zend_result status = pdo_duckdb_json_node_impl(context, input, depth, out);
	pdo_duckdb_value_frame_clear(&context->frames[depth]);
	return pdo_duckdb_value_has_oom() ? FAILURE : status;
}

static zend_result pdo_duckdb_variant_native(pdo_duckdb_value_context *context,
		const pdd_bridge_variant *node, unsigned depth, zval *out);

static zend_result pdo_duckdb_variant_native_impl(pdo_duckdb_value_context *context,
		const pdd_bridge_variant *node, unsigned depth, zval *out)
{
	pdo_duckdb_value_frame *frame = &context->frames[depth];
	pdd_bridge_variant_kind kind;
	idx_t count;
	if (pdd_bridge_variant_info(node, &kind, &count, &context->error) != PDD_BRIDGE_OK) return FAILURE;
	if (kind == PDD_BRIDGE_VARIANT_SQL_NULL) {
		ZVAL_NULL(out);
		return SUCCESS;
	}
	if (kind == PDD_BRIDGE_VARIANT_NULL) {
		pdo_duckdb_value_tag(out, "NULL", sizeof("NULL") - 1);
		ZVAL_NULL(&frame->item);
		pdo_duckdb_value_insert(out, "value", sizeof("value") - 1, &frame->item);
		return SUCCESS;
	}
	if (kind == PDD_BRIDGE_VARIANT_SCALAR) {
		if (pdd_bridge_variant_scalar(node, &frame->scalar, &context->error) != PDD_BRIDGE_OK
				|| pdd_bridge_value_from_c(frame->scalar, &frame->value, &context->error) != PDD_BRIDGE_OK
				|| pdd_bridge_value_type(frame->value, &frame->type, &context->error) != PDD_BRIDGE_OK
				|| pdd_bridge_type_declaration(frame->type, &frame->bytes[0], &context->error) != PDD_BRIDGE_OK) return FAILURE;
		pdo_duckdb_value_tag(out, frame->bytes[0].data, frame->bytes[0].length);
		if (pdo_duckdb_value_scalar(context, frame, duckdb_get_type_id(frame->type), &frame->item) == FAILURE) return FAILURE;
		pdo_duckdb_value_insert(out, "value", sizeof("value") - 1, &frame->item);
		return SUCCESS;
	}
	if (pdo_duckdb_value_count(context, count) == FAILURE) return FAILURE;
	bool object = kind == PDD_BRIDGE_VARIANT_OBJECT;
	pdo_duckdb_value_tag(out, object ? "OBJECT" : "ARRAY", object ? sizeof("OBJECT") - 1 : sizeof("ARRAY") - 1);
	array_init_size(&frame->payload, (uint32_t)count);
	for (idx_t i = 0; i < count; i++) {
		if (pdd_bridge_variant_child(node, i, &frame->variant, &context->error) != PDD_BRIDGE_OK) return FAILURE;
		if (pdo_duckdb_variant_native(context, frame->variant, depth + 1, &frame->item) == FAILURE) return FAILURE;
		pdd_bridge_variant_destroy(&frame->variant);
		if (object) {
			if (pdd_bridge_variant_key(node, i, &frame->bytes[0], &context->error) != PDD_BRIDGE_OK) return FAILURE;
			array_init_size(&frame->entry, 2);
			pdo_duckdb_value_insert_string(&frame->entry, "key", sizeof("key") - 1, frame->bytes[0].data, frame->bytes[0].length);
			pdd_bridge_bytes_free(&frame->bytes[0]);
			pdo_duckdb_value_insert(&frame->entry, "value", sizeof("value") - 1, &frame->item);
			pdo_duckdb_value_append(&frame->payload, &frame->entry);
		} else {
			pdo_duckdb_value_append(&frame->payload, &frame->item);
		}
	}
	pdo_duckdb_value_insert(out, "value", sizeof("value") - 1, &frame->payload);
	return SUCCESS;
}

static zend_result pdo_duckdb_variant_native(pdo_duckdb_value_context *context,
		const pdd_bridge_variant *node, unsigned depth, zval *out)
{
	if (pdo_duckdb_value_depth(context, depth) == FAILURE) return FAILURE;
	zend_result status = pdo_duckdb_variant_native_impl(context, node, depth, out);
	pdo_duckdb_value_frame_clear(&context->frames[depth]);
	return pdo_duckdb_value_has_oom() ? FAILURE : status;
}

static zend_result pdo_duckdb_value_native_at(pdo_duckdb_value_context *context, duckdb_vector vector,
		idx_t row, idx_t row_count, unsigned depth, zval *out);

static zend_result pdo_duckdb_value_native_impl(pdo_duckdb_value_context *context, duckdb_vector vector,
		idx_t row, idx_t row_count, unsigned depth, zval *out)
{
	pdo_duckdb_value_frame *frame = &context->frames[depth];
	if (!vector || row >= row_count) return pdo_duckdb_value_fail(context, "DuckDB value row is out of bounds");
	uint64_t *validity = duckdb_vector_get_validity(vector);
	if (validity && !duckdb_validity_row_is_valid(validity, row)) {
		ZVAL_NULL(out);
		return SUCCESS;
	}
	frame->type = duckdb_vector_get_column_type(vector);
	if (!frame->type) return pdo_duckdb_value_fail(context, "DuckDB value has no logical type");
	duckdb_type type = duckdb_get_type_id(frame->type);
	if (type == DUCKDB_TYPE_SQLNULL) {
		ZVAL_NULL(out);
		return SUCCESS;
	}
	if (type == DUCKDB_TYPE_VARIANT) {
		if (pdd_bridge_variant_from_vector(vector, row, row_count, &frame->variant, &context->error) != PDD_BRIDGE_OK) return FAILURE;
		return pdo_duckdb_variant_native(context, frame->variant, depth + 1, out);
	}
	if (type == DUCKDB_TYPE_VARCHAR) {
		if (pdd_bridge_type_alias(frame->type, &frame->bytes[0], &context->error) != PDD_BRIDGE_OK) return FAILURE;
		if (frame->bytes[0].length == sizeof("JSON") - 1 && memcmp(frame->bytes[0].data, "JSON", sizeof("JSON") - 1) == 0) {
			duckdb_string_t text = ((duckdb_string_t *)duckdb_vector_get_data(vector))[row];
			pdo_duckdb_json_input input = {duckdb_string_t_data(&text), (size_t)duckdb_string_t_length(text), 0};
			pdo_duckdb_value_tag(out, "JSON", sizeof("JSON") - 1);
			if (pdo_duckdb_json_node(context, &input, depth + 1, &frame->item) == FAILURE) return FAILURE;
			pdo_duckdb_json_space(&input);
			if (input.position != input.length) return pdo_duckdb_value_fail(context, "DuckDB JSON has trailing data");
			pdo_duckdb_value_insert(out, "value", sizeof("value") - 1, &frame->item);
			return SUCCESS;
		}
		pdd_bridge_bytes_free(&frame->bytes[0]);
	}
	if (type == DUCKDB_TYPE_VARCHAR || type == DUCKDB_TYPE_BLOB) {
		const char *data;
		size_t length;
		if (pdd_bridge_value_flat_string(vector, row, &data, &length)) {
			return pdo_duckdb_value_set_string(out, data, length);
		}
	}
	if (type == DUCKDB_TYPE_GEOMETRY) {
		duckdb_string_t bytes = ((duckdb_string_t *)duckdb_vector_get_data(vector))[row];
		return pdo_duckdb_value_geometry(context, (const unsigned char *)duckdb_string_t_data(&bytes),
			duckdb_string_t_length(bytes), out);
	}
	if (type == DUCKDB_TYPE_FLOAT || type == DUCKDB_TYPE_DOUBLE) {
		const void *data = duckdb_vector_get_data(vector);
		ZVAL_DOUBLE(out, type == DUCKDB_TYPE_FLOAT ? (double)((const float *)data)[row] : ((const double *)data)[row]);
		return SUCCESS;
	}
	if (pdo_duckdb_fast_col_to_string(type, frame->type, duckdb_vector_get_data(vector), row, out)) {
		return SUCCESS;
	}
	if (type == DUCKDB_TYPE_LIST || type == DUCKDB_TYPE_ARRAY || type == DUCKDB_TYPE_MAP) {
		idx_t offset, count, child_count;
		duckdb_vector child;
		if (type == DUCKDB_TYPE_ARRAY) {
			count = duckdb_array_type_array_size(frame->type);
			if (count && row_count > UINT64_MAX / count) return pdo_duckdb_value_fail(context, "DuckDB array size overflows");
			offset = row * count;
			child_count = row_count * count;
			child = duckdb_array_vector_get_child(vector);
		} else {
			duckdb_list_entry entry = ((duckdb_list_entry *)duckdb_vector_get_data(vector))[row];
			offset = entry.offset;
			count = entry.length;
			child_count = duckdb_list_vector_get_size(vector);
			if (offset > child_count || count > child_count - offset) return pdo_duckdb_value_fail(context, "DuckDB list range is out of bounds");
			child = duckdb_list_vector_get_child(vector);
		}
		if (pdo_duckdb_value_count(context, count) == FAILURE) return FAILURE;
		array_init_size(out, (uint32_t)count);
		if (type != DUCKDB_TYPE_MAP && count && child) {
			const void *data;
			/* On 32-bit PHP, wider types retain their exact decimal-string fallback. */
			duckdb_type leaf_type = pdd_bridge_value_flat_numeric_data(child, SIZEOF_ZEND_LONG >= 8, &data);
			if (leaf_type != DUCKDB_TYPE_INVALID) {
				if (pdo_duckdb_value_depth(context, depth + 1) == FAILURE) return FAILURE;
				uint64_t *child_validity = duckdb_vector_get_validity(child);
				for (idx_t i = 0; i < count; i++) {
					idx_t index = offset + i;
					if (child_validity && !duckdb_validity_row_is_valid(child_validity, index)) {
						ZVAL_NULL(&frame->item);
					} else if (leaf_type == DUCKDB_TYPE_BOOLEAN) {
						ZVAL_LONG(&frame->item, ((const bool *)data)[index] ? 1 : 0);
					} else if (leaf_type == DUCKDB_TYPE_SMALLINT) {
						ZVAL_LONG(&frame->item, ((const int16_t *)data)[index]);
					} else if (leaf_type == DUCKDB_TYPE_INTEGER) {
						ZVAL_LONG(&frame->item, ((const int32_t *)data)[index]);
					} else if (leaf_type == DUCKDB_TYPE_TINYINT) {
						ZVAL_LONG(&frame->item, ((const int8_t *)data)[index]);
					} else if (leaf_type == DUCKDB_TYPE_UTINYINT) {
						ZVAL_LONG(&frame->item, ((const uint8_t *)data)[index]);
					} else if (leaf_type == DUCKDB_TYPE_USMALLINT) {
						ZVAL_LONG(&frame->item, ((const uint16_t *)data)[index]);
					} else if (leaf_type == DUCKDB_TYPE_UINTEGER) {
						ZVAL_LONG(&frame->item, (zend_long)((const uint32_t *)data)[index]);
					} else if (leaf_type == DUCKDB_TYPE_BIGINT) {
						ZVAL_LONG(&frame->item, (zend_long)((const int64_t *)data)[index]);
					} else {
						double value = leaf_type == DUCKDB_TYPE_FLOAT
							? (double)((const float *)data)[index] : ((const double *)data)[index];
						ZVAL_DOUBLE(&frame->item, value);
					}
					pdo_duckdb_value_append(out, &frame->item);
					if (pdo_duckdb_value_has_oom()) return FAILURE;
				}
				return SUCCESS;
			}
			leaf_type = pdd_bridge_value_flat_formatted_data(child, &data);
			if (leaf_type != DUCKDB_TYPE_INVALID) {
				if (pdo_duckdb_value_depth(context, depth + 1) == FAILURE) return FAILURE;
				uint64_t *child_validity = duckdb_vector_get_validity(child);
				for (idx_t i = 0; i < count; i++) {
					idx_t index = offset + i;
					if (child_validity && !duckdb_validity_row_is_valid(child_validity, index)) {
						ZVAL_NULL(&frame->item);
					} else if (!pdo_duckdb_fast_col_to_string(leaf_type, NULL, (void *)data,
							index, &frame->item)) {
						/* Infinities, BC dates and out-of-range timestamps still use
						 * the ordinary, exception-safe scalar conversion. */
						if (pdo_duckdb_value_native_at(context, child, index, child_count,
								depth + 1, &frame->item) == FAILURE) return FAILURE;
					}
					pdo_duckdb_value_append(out, &frame->item);
					if (pdo_duckdb_value_has_oom()) return FAILURE;
				}
				return SUCCESS;
			}
			if (pdd_bridge_value_flat_decimal_data(child, &data)) {
				if (pdo_duckdb_value_depth(context, depth + 1) == FAILURE) return FAILURE;
				pdo_duckdb_value_frame *leaf = &context->frames[depth + 1];
				leaf->type = duckdb_vector_get_column_type(child);
				if (!leaf->type) return pdo_duckdb_value_fail(context, "DuckDB value has no logical type");
				uint64_t *child_validity = duckdb_vector_get_validity(child);
				for (idx_t i = 0; i < count; i++) {
					idx_t index = offset + i;
					if (child_validity && !duckdb_validity_row_is_valid(child_validity, index)) {
						ZVAL_NULL(&frame->item);
					} else {
						/* The bridge checked the metadata and physical layout. */
						pdo_duckdb_fast_col_to_string(DUCKDB_TYPE_DECIMAL, leaf->type,
							(void *)data, index, &frame->item);
					}
					pdo_duckdb_value_append(out, &frame->item);
					if (pdo_duckdb_value_has_oom()) return FAILURE;
				}
				pdo_duckdb_value_frame_clear(leaf);
				return SUCCESS;
			}
			const void *enum_labels;
			idx_t enum_size;
			duckdb_type enum_storage = pdd_bridge_value_flat_enum_data(child, &data, &enum_labels, &enum_size);
			if (enum_storage != DUCKDB_TYPE_INVALID) {
				if (pdo_duckdb_value_depth(context, depth + 1) == FAILURE) return FAILURE;
				uint64_t *child_validity = duckdb_vector_get_validity(child);
				for (idx_t i = 0; i < count; i++) {
					idx_t index = offset + i;
					if (child_validity && !duckdb_validity_row_is_valid(child_validity, index)) {
						ZVAL_NULL(&frame->item);
					} else {
						idx_t label = enum_storage == DUCKDB_TYPE_UTINYINT ? ((const uint8_t *)data)[index]
							: enum_storage == DUCKDB_TYPE_USMALLINT ? ((const uint16_t *)data)[index]
							: ((const uint32_t *)data)[index];
						if (label >= enum_size) {
							if (pdo_duckdb_value_native_at(context, child, index, child_count,
									depth + 1, &frame->item) == FAILURE) return FAILURE;
						} else {
							duckdb_string_t text = ((const duckdb_string_t *)enum_labels)[label];
							if (pdo_duckdb_value_set_string(&frame->item, duckdb_string_t_data(&text),
									duckdb_string_t_length(text)) == FAILURE) return FAILURE;
						}
					}
					pdo_duckdb_value_append(out, &frame->item);
					if (pdo_duckdb_value_has_oom()) return FAILURE;
				}
				return SUCCESS;
			}
			if (pdd_bridge_value_flat_string_data(child, &data)) {
				if (pdo_duckdb_value_depth(context, depth + 1) == FAILURE) return FAILURE;
				uint64_t *child_validity = duckdb_vector_get_validity(child);
				/* Borrow two recent strings from this payload, which owns them
				 * until the collection is returned or destroyed on failure. */
				zend_string *recent[2] = {NULL, NULL};
				for (idx_t i = 0; i < count; i++) {
					idx_t index = offset + i;
					if (child_validity && !duckdb_validity_row_is_valid(child_validity, index)) {
						ZVAL_NULL(&frame->item);
					} else {
						duckdb_string_t text = ((const duckdb_string_t *)data)[index];
						const char *bytes = duckdb_string_t_data(&text);
						size_t length = duckdb_string_t_length(text);
						if (count >= 8 && length >= 8 && length <= 64) {
							if (recent[0] && ZSTR_LEN(recent[0]) == length &&
									memcmp(ZSTR_VAL(recent[0]), bytes, length) == 0) {
								ZVAL_STR_COPY(&frame->item, recent[0]);
							} else if (recent[1] && ZSTR_LEN(recent[1]) == length &&
									memcmp(ZSTR_VAL(recent[1]), bytes, length) == 0) {
								ZVAL_STR_COPY(&frame->item, recent[1]);
								recent[1] = recent[0];
								recent[0] = Z_STR(frame->item);
							} else {
								if (pdo_duckdb_value_set_string(&frame->item, bytes, length) == FAILURE) return FAILURE;
								recent[1] = recent[0];
								recent[0] = Z_STR(frame->item);
							}
						} else if (pdo_duckdb_value_set_string(&frame->item, bytes, length) == FAILURE) {
							return FAILURE;
						}
					}
					pdo_duckdb_value_append(out, &frame->item);
					if (pdo_duckdb_value_has_oom()) return FAILURE;
				}
				return SUCCESS;
			}
		}
		for (idx_t i = 0; i < count; i++) {
			if (type == DUCKDB_TYPE_MAP) {
				if (pdo_duckdb_value_native_at(context, duckdb_struct_vector_get_child(child, 0), offset + i,
						child_count, depth + 1, &frame->key) == FAILURE
						|| pdo_duckdb_value_native_at(context, duckdb_struct_vector_get_child(child, 1), offset + i,
						child_count, depth + 1, &frame->item) == FAILURE) return FAILURE;
				array_init_size(&frame->entry, 2);
				pdo_duckdb_value_insert(&frame->entry, "key", sizeof("key") - 1, &frame->key);
				pdo_duckdb_value_insert(&frame->entry, "value", sizeof("value") - 1, &frame->item);
				pdo_duckdb_value_append(out, &frame->entry);
			} else {
				if (pdo_duckdb_value_native_at(context, child, offset + i, child_count, depth + 1, &frame->item) == FAILURE) return FAILURE;
				pdo_duckdb_value_append(out, &frame->item);
			}
		}
		return SUCCESS;
	}
	if (type == DUCKDB_TYPE_STRUCT) {
		bool tuple;
		idx_t count = duckdb_struct_type_child_count(frame->type);
		if (pdo_duckdb_value_count(context, count) == FAILURE
				|| pdd_bridge_type_is_tuple(frame->type, &tuple, &context->error) != PDD_BRIDGE_OK) return FAILURE;
		array_init_size(out, (uint32_t)count);
		for (idx_t i = 0; i < count; i++) {
			if (pdo_duckdb_value_native_at(context, duckdb_struct_vector_get_child(vector, i), row,
					row_count, depth + 1, &frame->item) == FAILURE) return FAILURE;
			if (tuple) {
				pdo_duckdb_value_append(out, &frame->item);
			} else {
				if (pdd_bridge_type_field_name(frame->type, i, &frame->bytes[0], &context->error) != PDD_BRIDGE_OK) return FAILURE;
				pdo_duckdb_value_insert(out, frame->bytes[0].data, frame->bytes[0].length, &frame->item);
				pdd_bridge_bytes_free(&frame->bytes[0]);
			}
		}
		return SUCCESS;
	}
	if (type == DUCKDB_TYPE_UNION) {
		duckdb_vector tags = duckdb_struct_vector_get_child(vector, 0);
		idx_t tag = ((uint8_t *)duckdb_vector_get_data(tags))[row];
		if (tag >= duckdb_union_type_member_count(frame->type)) return pdo_duckdb_value_fail(context, "DuckDB union tag is out of bounds");
		if (pdd_bridge_type_field_name(frame->type, tag, &frame->bytes[0], &context->error) != PDD_BRIDGE_OK) return FAILURE;
		array_init_size(out, 2);
		pdo_duckdb_value_insert_string(out, "tag", sizeof("tag") - 1, frame->bytes[0].data, frame->bytes[0].length);
		if (pdo_duckdb_value_native_at(context, duckdb_struct_vector_get_child(vector, tag + 1), row,
				row_count, depth + 1, &frame->item) == FAILURE) return FAILURE;
		pdo_duckdb_value_insert(out, "value", sizeof("value") - 1, &frame->item);
		return SUCCESS;
	}
	if (type == DUCKDB_TYPE_BOOLEAN || type == DUCKDB_TYPE_TINYINT || type == DUCKDB_TYPE_SMALLINT
			|| type == DUCKDB_TYPE_INTEGER || type == DUCKDB_TYPE_BIGINT || type == DUCKDB_TYPE_UTINYINT
			|| type == DUCKDB_TYPE_USMALLINT || type == DUCKDB_TYPE_UINTEGER) {
		int64_t integer;
		if (pdd_bridge_value_flat_integer(vector, row, &integer)) {
#if SIZEOF_ZEND_LONG < 8
			/* Keep the bridge's exact decimal-string fallback on 32-bit PHP. */
			if (integer >= ZEND_LONG_MIN && integer <= ZEND_LONG_MAX)
#endif
			{
				ZVAL_LONG(out, (zend_long)integer);
				return SUCCESS;
			}
		}
	}
	if (pdd_bridge_value_from_vector(vector, row, row_count, &frame->value, &context->error) != PDD_BRIDGE_OK
			|| pdd_bridge_value_to_c(frame->value, &frame->scalar, &context->error) != PDD_BRIDGE_OK) return FAILURE;
	return pdo_duckdb_value_scalar(context, frame, type, out);
}

static zend_result pdo_duckdb_value_native_at(pdo_duckdb_value_context *context, duckdb_vector vector,
		idx_t row, idx_t row_count, unsigned depth, zval *out)
{
	if (pdo_duckdb_value_depth(context, depth) == FAILURE) return FAILURE;
	zend_result status = pdo_duckdb_value_native_impl(context, vector, row, row_count, depth, out);
	pdo_duckdb_value_frame_clear(&context->frames[depth]);
	return pdo_duckdb_value_has_oom() ? FAILURE : status;
}

static zend_result pdo_duckdb_value_wrap_column(pdo_duckdb_value_context *context,
		duckdb_vector vector, zend_string **type_text, zval *out)
{
	if (Z_TYPE_P(out) == IS_NULL) return SUCCESS;
	pdo_duckdb_value_frame *frame = &context->frames[0];
	frame->type = duckdb_vector_get_column_type(vector);
	if (!frame->type) return pdo_duckdb_value_fail(context, "DuckDB value has no logical type");
	bool tagged = false;
	switch (duckdb_get_type_id(frame->type)) {
		case DUCKDB_TYPE_VARIANT:
			tagged = true;
			break;
		case DUCKDB_TYPE_VARCHAR:
			if (pdd_bridge_type_alias(frame->type, &frame->bytes[0], &context->error) != PDD_BRIDGE_OK) return FAILURE;
			if (frame->bytes[0].length != sizeof("JSON") - 1
					|| memcmp(frame->bytes[0].data, "JSON", sizeof("JSON") - 1) != 0) return SUCCESS;
			tagged = true;
			break;
		case DUCKDB_TYPE_LIST:
		case DUCKDB_TYPE_ARRAY:
		case DUCKDB_TYPE_STRUCT:
		case DUCKDB_TYPE_MAP:
		case DUCKDB_TYPE_UNION:
			break;
		default:
			return SUCCESS;
	}
	ZVAL_COPY_VALUE(&frame->payload, out);
	ZVAL_UNDEF(out);
	if (tagged) {
		if (Z_TYPE(frame->payload) != IS_ARRAY) return pdo_duckdb_value_fail(context, "DuckDB tagged value has an invalid representation");
		zval *type = zend_hash_str_find(Z_ARRVAL(frame->payload), "type", sizeof("type") - 1);
		zval *value = zend_hash_str_find(Z_ARRVAL(frame->payload), "value", sizeof("value") - 1);
		if (!type || Z_TYPE_P(type) != IS_STRING || !value) return pdo_duckdb_value_fail(context, "DuckDB tagged value has an invalid representation");
		ZVAL_COPY_VALUE(&frame->key, type);
		ZVAL_UNDEF(type);
		ZVAL_COPY_VALUE(&frame->item, value);
		ZVAL_UNDEF(value);
	} else {
		if (!*type_text) {
			if (pdd_bridge_type_declaration(frame->type, &frame->bytes[0], &context->error) != PDD_BRIDGE_OK) return FAILURE;
			*type_text = pdo_duckdb_value_string_init(frame->bytes[0].data, frame->bytes[0].length);
			if (!*type_text) return FAILURE;
		}
		ZVAL_STR_COPY(&frame->key, *type_text);
		ZVAL_COPY_VALUE(&frame->item, &frame->payload);
		ZVAL_UNDEF(&frame->payload);
	}
	object_init(out);
	HashTable *properties = zend_std_get_properties(Z_OBJ_P(out));
	pdo_duckdb_value_hash_insert(properties, "type", sizeof("type") - 1, &frame->key);
	pdo_duckdb_value_hash_insert(properties, "value", sizeof("value") - 1, &frame->item);
	return SUCCESS;
}

static zend_result pdo_duckdb_value_convert(duckdb_vector vector, idx_t row, idx_t row_count,
		bool native, zend_string **type_text, zval *out, zend_string **error)
{
	ZVAL_UNDEF(out);
	*error = NULL;
	if (pdo_duckdb_value_has_oom()) return FAILURE;
	pdo_duckdb_value_context *context = malloc(sizeof(*context));
	if (!context) {
		*error = zend_string_init("Unable to allocate DuckDB value conversion state", sizeof("Unable to allocate DuckDB value conversion state") - 1, 0);
		return FAILURE;
	}
	memset(context, 0, offsetof(pdo_duckdb_value_context, frames));
	zend_result status = FAILURE;
	zend_try {
		if (native) {
			status = pdo_duckdb_value_native_at(context, vector, row, row_count, 0, out);
			if (status == SUCCESS) status = pdo_duckdb_value_wrap_column(context, vector, type_text, out);
		} else if (pdo_duckdb_value_depth(context, 0) == SUCCESS) {
			pdo_duckdb_value_frame *frame = &context->frames[0];
			if (pdd_bridge_value_from_vector(vector, row, row_count, &frame->value, &context->error) == PDD_BRIDGE_OK) {
				status = pdo_duckdb_value_string(context, frame, out);
			}
		}
		if (pdo_duckdb_value_has_oom()) status = FAILURE;
		if (status == FAILURE && !pdo_duckdb_value_has_oom()) {
			const char *message = context->error.data ? context->error.data : context->message;
			size_t length = context->error.data ? context->error.length : (message ? strlen(message) : 0);
			if (!message) {
				message = "Unable to convert DuckDB value";
				length = sizeof("Unable to convert DuckDB value") - 1;
			}
			*error = zend_string_init(message, length, 0);
		}
	} zend_catch {
		pdo_duckdb_value_context_clear(context);
		free(context);
		if (!Z_ISUNDEF_P(out)) {
			zval_ptr_dtor(out);
			ZVAL_UNDEF(out);
		}
		zend_bailout();
	} zend_end_try();
	if (status == SUCCESS) {
		/* The native, JSON and VARIANT walkers cleared their frames on return.
		 * Only the root may still own textual conversion or column wrapper state. */
		pdo_duckdb_value_frame_clear(&context->frames[0]);
		pdd_bridge_error_free(&context->error);
	} else {
		pdo_duckdb_value_context_clear(context);
	}
	free(context);
	if (status == FAILURE && !Z_ISUNDEF_P(out)) {
		zval_ptr_dtor(out);
		ZVAL_UNDEF(out);
	}
	return status;
}

zend_result pdo_duckdb_value_native_column(duckdb_vector vector, idx_t row, idx_t row_count,
		zend_string **type_text, zval *out, zend_string **error)
{
	return pdo_duckdb_value_convert(vector, row, row_count, true, type_text, out, error);
}

zend_result pdo_duckdb_value_render(duckdb_vector vector, idx_t row, idx_t row_count,
		zval *out, zend_string **error)
{
	return pdo_duckdb_value_convert(vector, row, row_count, false, NULL, out, error);
}

zend_result pdo_duckdb_value_is_structured(duckdb_logical_type type, bool *out, zend_string **error)
{
	*out = false;
	*error = NULL;
	switch (duckdb_get_type_id(type)) {
		case DUCKDB_TYPE_LIST:
		case DUCKDB_TYPE_ARRAY:
		case DUCKDB_TYPE_STRUCT:
		case DUCKDB_TYPE_MAP:
		case DUCKDB_TYPE_UNION:
		case DUCKDB_TYPE_VARIANT:
			*out = true;
			return SUCCESS;
		case DUCKDB_TYPE_VARCHAR: {
			pdd_bridge_bytes alias = {0};
			pdd_bridge_error bridge_error = {0};
			pdd_bridge_status status = pdd_bridge_type_alias(type, &alias, &bridge_error);
			*out = status == PDD_BRIDGE_OK && alias.length == sizeof("JSON") - 1
				&& memcmp(alias.data, "JSON", sizeof("JSON") - 1) == 0;
			zend_try {
				if (status != PDD_BRIDGE_OK) {
					*error = zend_string_init(bridge_error.data ? bridge_error.data : "Unable to inspect DuckDB type",
						bridge_error.data ? bridge_error.length : sizeof("Unable to inspect DuckDB type") - 1, 0);
				}
			} zend_catch {
				pdd_bridge_bytes_free(&alias);
				pdd_bridge_error_free(&bridge_error);
				zend_bailout();
			} zend_end_try();
			pdd_bridge_bytes_free(&alias);
			pdd_bridge_error_free(&bridge_error);
			return status == PDD_BRIDGE_OK ? SUCCESS : FAILURE;
		}
		default:
			return SUCCESS;
	}
}
