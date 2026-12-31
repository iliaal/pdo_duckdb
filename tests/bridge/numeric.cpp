#include "pdo_duckdb_bridge_types.h"
#include "pdo_duckdb_bridge_internal.hpp"
#include "duckdb/common/types/vector.hpp"
#include "duckdb/common/types/bit.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define REQUIRE(expression) do { \
    if (!(expression)) { std::fprintf(stderr, "Failed at %d: %s\n", __LINE__, #expression); std::exit(1); } \
} while (0)

static void test_flat_strings() {
    const auto value = duckdb::Value("constant");
#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
    duckdb::Vector constant(value, duckdb::count_t(4));
#else
    duckdb::Vector constant(value);
#endif
    const char *data = nullptr;
    size_t length = 0;
    const void *storage = nullptr;
    REQUIRE(!pdd_bridge_value_flat_string_data(reinterpret_cast<duckdb_vector>(&constant), &storage) && !storage);
    REQUIRE(!pdd_bridge_value_flat_string(reinterpret_cast<duckdb_vector>(&constant), 0, &data, &length));

    duckdb_logical_type types[] = {duckdb_create_logical_type(DUCKDB_TYPE_VARCHAR),
                                 duckdb_create_logical_type(DUCKDB_TYPE_BLOB),
                                 duckdb_create_logical_type(DUCKDB_TYPE_BIT),
                                 duckdb_create_logical_type(DUCKDB_TYPE_VARCHAR)};
    duckdb_logical_type_set_alias(types[3], "JSON");
    auto chunk = duckdb_create_data_chunk(types, 4);
    REQUIRE(chunk != nullptr);
    duckdb_data_chunk_set_size(chunk, 3);
    static const char short_bytes[] = "a\0b";
    static const char long_bytes[] = "shipment-ref-0123456789\0end";
    for (idx_t c = 0; c < 2; c++) {
        const auto vector = duckdb_data_chunk_get_vector(chunk, c);
        duckdb_vector_assign_string_element_len(vector, 0, short_bytes, sizeof(short_bytes) - 1);
        duckdb_vector_assign_string_element_len(vector, 1, long_bytes, sizeof(long_bytes) - 1);
        duckdb_vector_assign_string_element_len(vector, 2, "", 0);
        REQUIRE(pdd_bridge_value_flat_string_data(vector, &storage));
        REQUIRE(storage == duckdb_vector_get_data(vector));
        REQUIRE(pdd_bridge_value_flat_string(vector, 0, &data, &length));
        REQUIRE(length == sizeof(short_bytes) - 1 && std::memcmp(data, short_bytes, length) == 0);
        REQUIRE(pdd_bridge_value_flat_string(vector, 1, &data, &length));
        REQUIRE(length == sizeof(long_bytes) - 1 && std::memcmp(data, long_bytes, length) == 0);
        REQUIRE(pdd_bridge_value_flat_string(vector, 2, &data, &length) && length == 0);
    }
    const auto bits = duckdb_data_chunk_get_vector(chunk, 2);
    const auto bit_bytes = duckdb::Bit::ToBit(duckdb::string_t("0101"));
    duckdb_vector_assign_string_element_len(bits, 0, bit_bytes.data(), bit_bytes.size());
    REQUIRE(!pdd_bridge_value_flat_string(bits, 0, &data, &length));
    REQUIRE(!pdd_bridge_value_flat_string_data(bits, &storage) && !storage);
    const auto json = duckdb_data_chunk_get_vector(chunk, 3);
    duckdb_vector_assign_string_element_len(json, 0, "{}", 2);
    REQUIRE(!pdd_bridge_value_flat_string_data(json, &storage) && !storage);
    auto &strings = *reinterpret_cast<duckdb::Vector *>(duckdb_data_chunk_get_vector(chunk, 0));
    duckdb::SelectionVector selection(2);
    selection.set_index(0, 1);
    selection.set_index(1, 0);
    strings.Slice(selection, 2);
    REQUIRE(strings.GetVectorType() == duckdb::VectorType::DICTIONARY_VECTOR);
    REQUIRE(!pdd_bridge_value_flat_string(reinterpret_cast<duckdb_vector>(&strings), 0, &data, &length));
    REQUIRE(!pdd_bridge_value_flat_string_data(reinterpret_cast<duckdb_vector>(&strings), &storage) && !storage);
    duckdb_destroy_data_chunk(&chunk);
    for (auto &type : types) duckdb_destroy_logical_type(&type);
}

static void test_flat_formatted_values() {
    const auto value = duckdb::Value::UUID("80000000-0000-0000-0000-000000000001");
#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
    duckdb::Vector constant(value, duckdb::count_t(4));
#else
    duckdb::Vector constant(value);
#endif
    const void *data = nullptr;
    REQUIRE(pdd_bridge_value_flat_formatted_data(reinterpret_cast<duckdb_vector>(&constant), &data)
            == DUCKDB_TYPE_INVALID && !data);

    const duckdb_type ids[] = {DUCKDB_TYPE_UUID, DUCKDB_TYPE_UBIGINT, DUCKDB_TYPE_HUGEINT, DUCKDB_TYPE_UHUGEINT,
        DUCKDB_TYPE_DATE, DUCKDB_TYPE_TIME, DUCKDB_TYPE_TIME_NS, DUCKDB_TYPE_TIME_TZ,
        DUCKDB_TYPE_TIMESTAMP, DUCKDB_TYPE_TIMESTAMP_S, DUCKDB_TYPE_TIMESTAMP_MS,
        DUCKDB_TYPE_TIMESTAMP_NS, DUCKDB_TYPE_TIMESTAMP_TZ, DUCKDB_TYPE_INTERVAL,
#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
        DUCKDB_TYPE_TIMESTAMP_TZ_NS,
#endif
    };
    for (auto id : ids) {
        duckdb_logical_type types[] = {duckdb_create_logical_type(id),
                                      duckdb_create_logical_type(id),
                                      duckdb_create_logical_type(DUCKDB_TYPE_INTEGER)};
        duckdb_logical_type_set_alias(types[1], "formatted_value_alias");
        auto chunk = duckdb_create_data_chunk(types, 3);
        REQUIRE(chunk != nullptr);
        duckdb_data_chunk_set_size(chunk, 3);
        auto vector = duckdb_data_chunk_get_vector(chunk, 0);
        REQUIRE(pdd_bridge_value_flat_formatted_data(vector, &data) == id
                && data == duckdb_vector_get_data(vector));
        REQUIRE(pdd_bridge_value_flat_formatted_data(duckdb_data_chunk_get_vector(chunk, 1), &data)
                == DUCKDB_TYPE_INVALID && !data);
        REQUIRE(pdd_bridge_value_flat_formatted_data(duckdb_data_chunk_get_vector(chunk, 2), &data)
                == DUCKDB_TYPE_INVALID && !data);
        auto &native = *reinterpret_cast<duckdb::Vector *>(vector);
        duckdb::SelectionVector selection(2);
        selection.set_index(0, 2);
        selection.set_index(1, 0);
        native.Slice(selection, 2);
        REQUIRE(native.GetVectorType() == duckdb::VectorType::DICTIONARY_VECTOR);
        REQUIRE(pdd_bridge_value_flat_formatted_data(vector, &data) == DUCKDB_TYPE_INVALID && !data);
        duckdb_destroy_data_chunk(&chunk);
        for (auto &type : types) duckdb_destroy_logical_type(&type);
    }
}

static void test_flat_enums() {
    for (idx_t n : {idx_t(3), idx_t(257), idx_t(65537)}) {
        std::vector<std::string> names;
        names.reserve(n);
        for (idx_t i = 0; i < n; i++) names.emplace_back("shipment-" + std::to_string(i));
        std::vector<const char *> labels;
        labels.reserve(n);
        for (const auto &name : names) labels.push_back(name.c_str());
        duckdb_logical_type types[] = {duckdb_create_enum_type(labels.data(), n),
                                      duckdb_create_enum_type(labels.data(), n),
                                      duckdb_create_logical_type(DUCKDB_TYPE_INTEGER)};
        duckdb_logical_type_set_alias(types[1], "enum_alias");
        auto chunk = duckdb_create_data_chunk(types, 3);
        REQUIRE(chunk != nullptr);
        duckdb_data_chunk_set_size(chunk, 3);
        auto vector = duckdb_data_chunk_get_vector(chunk, 0);
        const void *indices = nullptr, *dictionary = nullptr;
        idx_t size = 0;
        const auto storage = n <= 255 ? DUCKDB_TYPE_UTINYINT :
            n <= 65535 ? DUCKDB_TYPE_USMALLINT : DUCKDB_TYPE_UINTEGER;
        REQUIRE(pdd_bridge_value_flat_enum_data(vector, &indices, &dictionary, &size) == storage);
        REQUIRE(indices == duckdb_vector_get_data(vector) && dictionary && size == n);
        auto last = static_cast<const duckdb_string_t *>(dictionary)[n-1];
        REQUIRE(duckdb_string_t_length(last) == names.back().size());
        REQUIRE(std::memcmp(duckdb_string_t_data(&last), names.back().data(), names.back().size()) == 0);

        auto rejected = [&](duckdb_vector input) {
            REQUIRE(pdd_bridge_value_flat_enum_data(input, &indices, &dictionary, &size) == DUCKDB_TYPE_INVALID);
            REQUIRE(!indices && !dictionary && size == 0);
        };
        rejected(duckdb_data_chunk_get_vector(chunk, 1));
        rejected(duckdb_data_chunk_get_vector(chunk, 2));
        auto &native = *reinterpret_cast<duckdb::Vector *>(vector);
        duckdb::SelectionVector selection(2);
        selection.set_index(0, 2);
        selection.set_index(1, 0);
        native.Slice(selection, 2);
        REQUIRE(native.GetVectorType() == duckdb::VectorType::DICTIONARY_VECTOR);
        rejected(vector);
        // Restore a flat enum vector before probing malformed dictionary metadata.
        auto second = duckdb_create_data_chunk(types, 1);
        REQUIRE(second != nullptr);
        auto second_vector = duckdb_data_chunk_get_vector(second, 0);
        auto &second_native = *reinterpret_cast<duckdb::Vector *>(second_vector);
        auto &second_dict = const_cast<duckdb::Vector &>(duckdb::EnumType::GetValuesInsertOrder(second_native.GetType()));
        const_cast<duckdb::ValidityMask &>(duckdb::FlatVector::Validity(second_dict)).SetInvalid(0);
        rejected(second_vector);
        duckdb_destroy_data_chunk(&second);

        // An independently constructed dictionary isolates the layout guard.
        auto third_type = duckdb_create_enum_type(labels.data(), n);
        auto third = duckdb_create_data_chunk(&third_type, 1);
        REQUIRE(third != nullptr);
        auto third_vector = duckdb_data_chunk_get_vector(third, 0);
        auto &third_native = *reinterpret_cast<duckdb::Vector *>(third_vector);
        auto &third_dict = const_cast<duckdb::Vector &>(duckdb::EnumType::GetValuesInsertOrder(third_native.GetType()));
        third_dict.Slice(selection, 2);
        REQUIRE(third_dict.GetVectorType() == duckdb::VectorType::DICTIONARY_VECTOR);
        rejected(third_vector);
        duckdb_destroy_data_chunk(&third);
        duckdb_destroy_logical_type(&third_type);
        duckdb_destroy_data_chunk(&chunk);
        for (auto &t : types) duckdb_destroy_logical_type(&t);
    }
}

static void test_flat_decimals() {
    const auto value = duckdb::Value::DECIMAL(int16_t(123), 4, 2);
#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
    duckdb::Vector constant(value, duckdb::count_t(4));
#else
    duckdb::Vector constant(value);
#endif
    const void *data = &constant;
    REQUIRE(!pdd_bridge_value_flat_decimal_data(reinterpret_cast<duckdb_vector>(&constant), &data) && !data);
    for (uint8_t width : {uint8_t(4), uint8_t(9), uint8_t(18), uint8_t(38)}) {
        auto type = duckdb_create_decimal_type(width, 2);
        auto chunk = duckdb_create_data_chunk(&type, 1);
        REQUIRE(chunk != nullptr);
        duckdb_data_chunk_set_size(chunk, 3);
        auto vector = duckdb_data_chunk_get_vector(chunk, 0);
        REQUIRE(pdd_bridge_value_flat_decimal_data(vector, &data)
                && data == duckdb_vector_get_data(vector));
        auto &native = *reinterpret_cast<duckdb::Vector *>(vector);
        duckdb::SelectionVector selection(2);
        selection.set_index(0, 2);
        selection.set_index(1, 0);
        native.Slice(selection, 2);
        REQUIRE(native.GetVectorType() == duckdb::VectorType::DICTIONARY_VECTOR);
        REQUIRE(!pdd_bridge_value_flat_decimal_data(vector, &data) && !data);
        duckdb_destroy_data_chunk(&chunk);
        duckdb_destroy_logical_type(&type);
    }
}

int main() {
    test_flat_strings();
    test_flat_formatted_values();
    test_flat_decimals();
    test_flat_enums();
    const auto value = duckdb::Value::BIGINT(3141592);
#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
    duckdb::Vector constant(value, duckdb::count_t(4));
#else
    duckdb::Vector constant(value);
#endif
    REQUIRE(constant.GetVectorType() == duckdb::VectorType::CONSTANT_VECTOR);
    const auto vector = reinterpret_cast<duckdb_vector>(&constant);
    int64_t number = -1;
    REQUIRE(!pdd_bridge_value_flat_integer(vector, 0, &number));
    REQUIRE(number == -1);

    pdd_bridge_error error {};
    pdd_bridge_value *boxed = nullptr;
    duckdb_value scalar = nullptr;
    REQUIRE(pdd_bridge_value_from_vector(vector, 2, 4, &boxed, &error) == PDD_BRIDGE_OK);
    REQUIRE(pdd_bridge_value_to_c(boxed, &scalar, &error) == PDD_BRIDGE_OK);
    REQUIRE(duckdb_get_int64(scalar) == 3141592);
    duckdb_destroy_value(&scalar);
    pdd_bridge_value_destroy(&boxed);
    pdd_bridge_error_free(&error);

    const auto floating_value = duckdb::Value::DOUBLE(0.125);
    const auto integer_value = duckdb::Value::INTEGER(-123);
    const auto byte_value = duckdb::Value::TINYINT(-123);
    const auto bool_value = duckdb::Value::BOOLEAN(true);
#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
    duckdb::Vector floating_constant(floating_value, duckdb::count_t(4));
    duckdb::Vector integer_constant(integer_value, duckdb::count_t(4));
    duckdb::Vector byte_constant(byte_value, duckdb::count_t(4));
    duckdb::Vector bool_constant(bool_value, duckdb::count_t(4));
#else
    duckdb::Vector floating_constant(floating_value);
    duckdb::Vector integer_constant(integer_value);
    duckdb::Vector byte_constant(byte_value);
    duckdb::Vector bool_constant(bool_value);
#endif
    REQUIRE(floating_constant.GetVectorType() == duckdb::VectorType::CONSTANT_VECTOR);

    duckdb_logical_type types[] = {duckdb_create_logical_type(DUCKDB_TYPE_BOOLEAN),
                                 duckdb_create_logical_type(DUCKDB_TYPE_UINTEGER),
                                 duckdb_create_logical_type(DUCKDB_TYPE_DOUBLE),
                                 duckdb_create_logical_type(DUCKDB_TYPE_FLOAT),
                                 duckdb_create_logical_type(DUCKDB_TYPE_INTEGER),
                                 duckdb_create_logical_type(DUCKDB_TYPE_SMALLINT),
                                 duckdb_create_logical_type(DUCKDB_TYPE_TINYINT),
                                 duckdb_create_logical_type(DUCKDB_TYPE_UTINYINT),
                                 duckdb_create_logical_type(DUCKDB_TYPE_USMALLINT),
                                 duckdb_create_logical_type(DUCKDB_TYPE_BIGINT)};
    auto chunk = duckdb_create_data_chunk(types, 10);
    REQUIRE(chunk != nullptr);
    duckdb_data_chunk_set_size(chunk, 2);
    const auto booleans = duckdb_data_chunk_get_vector(chunk, 0);
    const auto unsigned_ints = duckdb_data_chunk_get_vector(chunk, 1);
    const auto doubles = duckdb_data_chunk_get_vector(chunk, 2);
    static_cast<bool *>(duckdb_vector_get_data(booleans))[0] = false;
    static_cast<bool *>(duckdb_vector_get_data(booleans))[1] = true;
    static_cast<uint32_t *>(duckdb_vector_get_data(unsigned_ints))[1] = UINT32_MAX;
    REQUIRE(pdd_bridge_value_flat_integer(booleans, 1, &number) && number == 1);
    REQUIRE(pdd_bridge_value_flat_integer(unsigned_ints, 1, &number) && number == UINT32_MAX);
    REQUIRE(!pdd_bridge_value_flat_integer(doubles, 1, &number));
    const auto floats = duckdb_data_chunk_get_vector(chunk, 3);
    static_cast<double *>(duckdb_vector_get_data(doubles))[1] = 0.125;
    static_cast<float *>(duckdb_vector_get_data(floats))[1] = 0.1f;
    const void *data = nullptr;
    REQUIRE(pdd_bridge_value_flat_numeric_data(booleans, false, &data) == DUCKDB_TYPE_BOOLEAN);
    REQUIRE(!static_cast<const bool *>(data)[0] && static_cast<const bool *>(data)[1]);
    REQUIRE(pdd_bridge_value_flat_numeric_data(reinterpret_cast<duckdb_vector>(&bool_constant), false, &data)
            == DUCKDB_TYPE_INVALID && !data);
    REQUIRE(pdd_bridge_value_flat_numeric_data(doubles, false, &data) == DUCKDB_TYPE_DOUBLE);
    REQUIRE(static_cast<const double *>(data)[1] == 0.125);
    REQUIRE(pdd_bridge_value_flat_numeric_data(unsigned_ints, false, &data) == DUCKDB_TYPE_INVALID && !data);
    REQUIRE(pdd_bridge_value_flat_numeric_data(unsigned_ints, true, &data) == DUCKDB_TYPE_UINTEGER);
    REQUIRE(static_cast<const uint32_t *>(data)[1] == UINT32_MAX);
    REQUIRE(pdd_bridge_value_flat_numeric_data(floats, false, &data) == DUCKDB_TYPE_FLOAT);
    REQUIRE(static_cast<const float *>(data)[1] == 0.1f);
    REQUIRE(pdd_bridge_value_flat_numeric_data(reinterpret_cast<duckdb_vector>(&floating_constant), false, &data)
            == DUCKDB_TYPE_INVALID && !data);
    const auto integers = duckdb_data_chunk_get_vector(chunk, 4);
    auto *integer_data = static_cast<int32_t *>(duckdb_vector_get_data(integers));
    integer_data[0] = INT32_MIN;
    integer_data[1] = INT32_MAX;
    REQUIRE(pdd_bridge_value_flat_numeric_data(integers, false, &data) == DUCKDB_TYPE_INTEGER);
    REQUIRE(static_cast<const int32_t *>(data)[0] == INT32_MIN && static_cast<const int32_t *>(data)[1] == INT32_MAX);
    REQUIRE(pdd_bridge_value_flat_numeric_data(reinterpret_cast<duckdb_vector>(&integer_constant), false, &data)
            == DUCKDB_TYPE_INVALID && !data);
    const auto shorts = duckdb_data_chunk_get_vector(chunk, 5);
    auto *short_data = static_cast<int16_t *>(duckdb_vector_get_data(shorts));
    short_data[0] = INT16_MIN;
    short_data[1] = INT16_MAX;
    REQUIRE(pdd_bridge_value_flat_numeric_data(shorts, false, &data) == DUCKDB_TYPE_SMALLINT);
    REQUIRE(static_cast<const int16_t *>(data)[0] == INT16_MIN && static_cast<const int16_t *>(data)[1] == INT16_MAX);
    const auto tinyints = duckdb_data_chunk_get_vector(chunk, 6);
    auto *tiny_data = static_cast<int8_t *>(duckdb_vector_get_data(tinyints));
    tiny_data[0] = INT8_MIN;
    tiny_data[1] = INT8_MAX;
    REQUIRE(pdd_bridge_value_flat_numeric_data(tinyints, false, &data) == DUCKDB_TYPE_TINYINT);
    REQUIRE(static_cast<const int8_t *>(data)[0] == INT8_MIN && static_cast<const int8_t *>(data)[1] == INT8_MAX);
    const auto unsigned_tinyints = duckdb_data_chunk_get_vector(chunk, 7);
    auto *unsigned_tiny_data = static_cast<uint8_t *>(duckdb_vector_get_data(unsigned_tinyints));
    unsigned_tiny_data[0] = 0;
    unsigned_tiny_data[1] = UINT8_MAX;
    REQUIRE(pdd_bridge_value_flat_numeric_data(unsigned_tinyints, false, &data) == DUCKDB_TYPE_UTINYINT);
    REQUIRE(static_cast<const uint8_t *>(data)[0] == 0 && static_cast<const uint8_t *>(data)[1] == UINT8_MAX);
    REQUIRE(pdd_bridge_value_flat_numeric_data(reinterpret_cast<duckdb_vector>(&byte_constant), false, &data)
            == DUCKDB_TYPE_INVALID && !data);
    const auto unsigned_shorts = duckdb_data_chunk_get_vector(chunk, 8);
    auto *unsigned_short_data = static_cast<uint16_t *>(duckdb_vector_get_data(unsigned_shorts));
    unsigned_short_data[0] = 0;
    unsigned_short_data[1] = UINT16_MAX;
    REQUIRE(pdd_bridge_value_flat_numeric_data(unsigned_shorts, false, &data) == DUCKDB_TYPE_USMALLINT);
    REQUIRE(static_cast<const uint16_t *>(data)[0] == 0 && static_cast<const uint16_t *>(data)[1] == UINT16_MAX);
    const auto bigints = duckdb_data_chunk_get_vector(chunk, 9);
    auto *bigint_data = static_cast<int64_t *>(duckdb_vector_get_data(bigints));
    bigint_data[0] = INT64_MIN;
    bigint_data[1] = INT64_MAX;
    REQUIRE(pdd_bridge_value_flat_numeric_data(bigints, false, &data) == DUCKDB_TYPE_INVALID && !data);
    REQUIRE(pdd_bridge_value_flat_numeric_data(bigints, true, &data) == DUCKDB_TYPE_BIGINT);
    REQUIRE(static_cast<const int64_t *>(data)[0] == INT64_MIN && static_cast<const int64_t *>(data)[1] == INT64_MAX);
    for (const auto &value : {duckdb::Value::USMALLINT(UINT16_MAX), duckdb::Value::UINTEGER(UINT32_MAX), duckdb::Value::BIGINT(INT64_MIN)}) {
#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
        duckdb::Vector constant(value, duckdb::count_t(4));
#else
        duckdb::Vector constant(value);
#endif
        REQUIRE(pdd_bridge_value_flat_numeric_data(reinterpret_cast<duckdb_vector>(&constant), true, &data)
                == DUCKDB_TYPE_INVALID && !data);
    }
    duckdb_destroy_data_chunk(&chunk);
    for (auto &type : types) duckdb_destroy_logical_type(&type);
}
