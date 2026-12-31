--TEST--
pdo_duckdb: the Appender builds nested values without casting children that have the right type
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
if (!function_exists('proc_open')) die('skip proc_open() unavailable');
if (getenv('TEST_PHP_EXTRA_ARGS') === false) die('skip needs run-tests.php child arguments');
if (PHP_OS_FAMILY !== 'Linux') die('skip needs the glibc loader');
require __DIR__ . '/257_appender_nested_float_narrowing.inc';
if (symbols_called('duckdb_create_double', 'STRUCT(x DOUBLE)', ['x' => 1.5]) !== 1) {
    die('skip the loader does not log calls between the driver and DuckDB');
}
?>
--FILE--
<?php
require __DIR__ . '/257_appender_nested_float_narrowing.inc';

$cast = '_ZNK6duckdb5Value13DefaultCastAsE';
// These cast every child inside DuckDB. The last one also looks for equal keys.
$engine = 'duckdb_create_(?:list|array|struct|map)_value';
// The step that turns uncast children into a value: 2.0's name, then 1.5's.
$direct = '_ZNK?6duckdb5Value(?:8WithType|11Reinterpret)E';

// [type, value, casts, DuckDB's own builders, direct]
$cases = [
    ['VARCHAR[]', ['a', 'b'], 0, 0, 1],
    ['VARCHAR[2]', ['a', 'b'], 0, 0, 1],
    ['VARCHAR[][]', [['a']], 0, 0, 1],
    ['FLOAT[2]', [0.5, 1.5], 0, 0, 1],
    ['DOUBLE[]', [0.5, null], 0, 0, 1],
    ['STRUCT(a INTEGER, b VARCHAR)', ['a' => 1, 'b' => 'x'], 0, 0, 1],
    ['MAP(VARCHAR, VARCHAR)', ['a' => 'x', 'b' => 'y'], 0, 0, 1],
    ['MAP(TINYINT, VARCHAR)', [1 => 'x'], 0, 0, 1],
    ['MAP(SMALLINT, VARCHAR)', [1 => 'x'], 0, 0, 1],
    ['MAP(INTEGER, VARCHAR)', [1 => 'x'], 0, 0, 1],
    ['MAP(BIGINT, VARCHAR)', [1 => 'x'], 0, 0, 1],
    ['MAP(UTINYINT, VARCHAR)', [1 => 'x'], 0, 0, 1],
    ['MAP(USMALLINT, VARCHAR)', [1 => 'x'], 0, 0, 1],
    ['MAP(UINTEGER, VARCHAR)', [1 => 'x'], 0, 0, 1],
    ['MAP(UBIGINT, VARCHAR)', [1 => 'x'], 0, 0, 1],
    ['VARCHAR[]', ['a', null], 0, 0, 1],
    ['STRUCT(d DATE)', ['d' => null], 0, 0, 1],
    // Any other child of another type is cast.
    ['DATE[]', ['2026-01-02'], 1, 0, 1],
    ['STRUCT(d DATE)', ['d' => '2026-01-02'], 1, 0, 1],
    ['MAP(VARCHAR, VARCHAR)', [1 => 'x'], 1, 0, 1],
    ['MAP(VARCHAR, DATE)', ['a' => '2026-01-02'], 1, 0, 1],
    // DuckDB looks for equal keys, unless the PHP array rules them out.
    ['MAP(VARCHAR, VARCHAR)', ['a' => 'x', 1 => 'y'], 0, 1, 0],
    ['MAP(INTEGER, VARCHAR)', ['01' => 'x'], 0, 1, 0],
    ['MAP(DATE, VARCHAR)', ['2026-01-02' => 'x'], 0, 1, 0],
    ['MAP(DOUBLE, VARCHAR)', [1 => 'x'], 0, 1, 0],
];
foreach ($cases as [$type, $value, $casts, $builders, $directs]) {
    $log = append_log($type, $value);
    $got = symbols_in($cast, $log) . symbols_in($engine, $log) . symbols_in($direct, $log);
    if ($got !== "$casts$builders$directs") {
        echo "$type ", json_encode($value), ": $got, expected $casts$builders$directs\n";
    }
}
echo "done\n";
?>
--EXPECT--
done
