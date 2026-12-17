--TEST--
pdo_duckdb: native nested integers preserve widths, NULLs and PDO boolean values
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$select = <<<'SQL'
SELECT struct_pack(
    flags := [true, false, NULL],
    tiny := [(-128)::TINYINT, 127::TINYINT],
    small := [(-32768)::SMALLINT, 32767::SMALLINT],
    small_list := [(-i)::SMALLINT, NULL, i::SMALLINT],
    small_array := [32767::SMALLINT, (-i)::SMALLINT, NULL]::SMALLINT[3],
    integer_values := [(-2147483648)::INTEGER, 2147483647::INTEGER],
    big := [(-9223372036854775808)::BIGINT, 1::BIGINT, 9223372036854775807::BIGINT],
    utiny := [0::UTINYINT, 255::UTINYINT],
    usmall := [0::USMALLINT, 65535::USMALLINT],
    uint_values := [0::UINTEGER, 4294967295::UINTEGER],
    unoptimized := [0.5::DOUBLE, NULL],
    readings := [i::INTEGER, NULL, (-i)::INTEGER]
) AS payload
FROM range(4099) t(i)
ORDER BY i
SQL;
$wide = static fn (string $v) => PHP_INT_SIZE === 8 ? (int) $v : $v;
$expected = [
    'flags' => [1, 0, null],
    'tiny' => [-128, 127],
    'small' => [-32768, 32767],
    'small_list' => [],
    'small_array' => [],
    'integer_values' => [(-2147483647 - 1), 2147483647],
    'big' => [$wide('-9223372036854775808'), 1, $wide('9223372036854775807')],
    'utiny' => [0, 255],
    'usmall' => [0, 65535],
    'uint_values' => [0, $wide('4294967295')],
    'unoptimized' => [0.5, null],
    'readings' => [],
];
$stmt = $db->query($select);
$i = 0;
while (($row = $stmt->fetchColumn()) !== false) {
    $expected['small_list'] = [-$i, null, $i];
    $expected['small_array'] = [32767, -$i, null];
    $expected['readings'] = [$i, null, -$i];
    if (!$row instanceof stdClass || $row->value !== $expected) {
        throw new RuntimeException("Unexpected native value at row $i");
    }
    $i++;
}
echo "Rows: $i\n";
?>
--EXPECT--
Rows: 4099
