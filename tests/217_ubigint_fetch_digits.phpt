--TEST--
pdo_duckdb: UBIGINT fetches preserve the full decimal spelling at scalar and nested positions
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$shape = "x, [x, NULL] AS list, [x, NULL]::UBIGINT[2] AS arr, {'id': x} AS st,
    MAP {'id': x} AS m, union_value(id := x) AS u";
$wantShape = "CAST(x AS VARCHAR) AS x, CAST([x, NULL] AS VARCHAR) AS list,
    CAST([x, NULL]::UBIGINT[2] AS VARCHAR) AS arr, CAST({'id': x} AS VARCHAR) AS st,
    CAST(MAP {'id': x} AS VARCHAR) AS m, CAST(union_value(id := x) AS VARCHAR) AS u";
$got = $db->prepare("SELECT $shape FROM (SELECT CAST(? AS UBIGINT) AS x)");
$want = $db->prepare("SELECT $wantShape FROM (SELECT CAST(? AS UBIGINT) AS x)");
$digits = [
    '0', '9', '10', '99', '100', '10001', '100020003', '999999999', '1000000000', '1000000000000000000',
    '2147483647', '2147483648', '4294967295', '4294967296',
    '9223372036854775807', '9223372036854775808', '18446744073709551615', null,
];
// Exercise every digit pair with a one-digit prefix and an interior 00.
for ($pair = 0; $pair < 100; $pair++) {
    $digits[] = sprintf('700%02d', $pair);
}
foreach ($digits as $value) {
    $got->execute([$value]);
    $want->execute([$value]);
    $row = $got->fetch(PDO::FETCH_ASSOC);
    $reference = $want->fetch(PDO::FETCH_ASSOC);
    if ($row['x'] !== $value || $row !== $reference) {
        throw new RuntimeException(var_export([$value, $row, $reference], true));
    }
}
echo "scalar and nested strings match DuckDB\n";

$db->setAttribute(PDO::DUCKDB_ATTR_NATIVE_STRUCTURES, true);
$row = $db->query("SELECT [0::UBIGINT, 18446744073709551615::UBIGINT, NULL]")->fetchColumn();
var_dump($row->value === ['0', '18446744073709551615', null]);
?>
--EXPECT--
scalar and nested strings match DuckDB
bool(true)
