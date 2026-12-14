#include "pdo_duckdb_bridge_types.h"
#include "pdo_duckdb_bridge_internal.hpp"
#include "duckdb/common/types/vector.hpp"
#include <cstdio>
#include <cstdlib>

#define REQUIRE(expression) do { \
    if (!(expression)) { std::fprintf(stderr, "Failed at %d: %s\n", __LINE__, #expression); std::exit(1); } \
} while (0)

int main() {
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
#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
    duckdb::Vector floating_constant(floating_value, duckdb::count_t(4));
#else
    duckdb::Vector floating_constant(floating_value);
#endif
    REQUIRE(floating_constant.GetVectorType() == duckdb::VectorType::CONSTANT_VECTOR);

    duckdb_logical_type types[] = {duckdb_create_logical_type(DUCKDB_TYPE_BOOLEAN),
                                 duckdb_create_logical_type(DUCKDB_TYPE_UINTEGER),
                                 duckdb_create_logical_type(DUCKDB_TYPE_DOUBLE),
                                 duckdb_create_logical_type(DUCKDB_TYPE_FLOAT)};
    auto chunk = duckdb_create_data_chunk(types, 4);
    REQUIRE(chunk != nullptr);
    duckdb_data_chunk_set_size(chunk, 2);
    const auto booleans = duckdb_data_chunk_get_vector(chunk, 0);
    const auto unsigned_ints = duckdb_data_chunk_get_vector(chunk, 1);
    const auto doubles = duckdb_data_chunk_get_vector(chunk, 2);
    static_cast<bool *>(duckdb_vector_get_data(booleans))[1] = true;
    static_cast<uint32_t *>(duckdb_vector_get_data(unsigned_ints))[1] = UINT32_MAX;
    REQUIRE(pdd_bridge_value_flat_integer(booleans, 1, &number) && number == 1);
    REQUIRE(pdd_bridge_value_flat_integer(unsigned_ints, 1, &number) && number == UINT32_MAX);
    REQUIRE(!pdd_bridge_value_flat_integer(doubles, 1, &number));
    const auto floats = duckdb_data_chunk_get_vector(chunk, 3);
    static_cast<double *>(duckdb_vector_get_data(doubles))[1] = 0.125;
    static_cast<float *>(duckdb_vector_get_data(floats))[1] = 0.1f;
    const void *data = nullptr;
    REQUIRE(pdd_bridge_value_flat_floating_data(doubles, &data) == DUCKDB_TYPE_DOUBLE);
    REQUIRE(static_cast<const double *>(data)[1] == 0.125);
    REQUIRE(pdd_bridge_value_flat_floating_data(unsigned_ints, &data) == DUCKDB_TYPE_INVALID && !data);
    REQUIRE(pdd_bridge_value_flat_floating_data(floats, &data) == DUCKDB_TYPE_FLOAT);
    REQUIRE(static_cast<const float *>(data)[1] == 0.1f);
    REQUIRE(pdd_bridge_value_flat_floating_data(reinterpret_cast<duckdb_vector>(&floating_constant), &data)
            == DUCKDB_TYPE_INVALID && !data);
    duckdb_destroy_data_chunk(&chunk);
    for (auto &type : types) duckdb_destroy_logical_type(&type);
}
