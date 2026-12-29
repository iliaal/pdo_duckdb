--TEST--
pdo_duckdb: the Appender builds a list of numbers without a DuckDB value per element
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

$one = 1;
$deep = [1];
for ($i = 1; $i < 128; $i++) {
    $deep = [$deep];
}

// The functions that build an element, NULL included, or a list from elements.
$symbols = 'duckdb_create_(?:bool|u?int(?:8|16|32|64)|float|double|null_value|list_value|array_value)';
$cases = [
    ['BOOLEAN[]', [true, 0, null], 0],
    ['TINYINT[]', [1, null], 0],
    ['SMALLINT[]', [1, null], 0],
    ['INTEGER[]', [1, null], 0],
    ['BIGINT[]', [1, null], 0],
    ['UTINYINT[]', [1, null], 0],
    ['USMALLINT[]', [1, null], 0],
    ['UINTEGER[]', [1, null], 0],
    ['UBIGINT[]', [1, null], 0],
    ['FLOAT[2]', [0.5, 1], 0],
    ['FLOAT[]', [NAN, -INF], 0],
    ['DOUBLE[]', [0.5, 1, null], 0],
    ['INTEGER[]', [&$one, &$one], 0],
    ['MAP(VARCHAR, DOUBLE[])', ['a' => [0.5]], 0],
    // Off the direct path: an element that needs a cast, another element type, no elements.
    ['DOUBLE[]', [0.5, 1, '2'], 2], // the DOUBLE constructor and the list
    ['INTEGER[]', [1, 2.5], 3],
    ['HUGEINT[]', [null], 2],
    ['INTEGER[]', [], 1],
    ['INTEGER[][]', [[1], [2]], 1], // the outer list
    ['INTEGER' . str_repeat('[]', 128), $deep, 1], // the 127 outer lists
];
foreach ($cases as [$type, $value, $want]) {
    $got = symbols_called($symbols, $type, $value);
    if ($got !== $want) {
        echo "$type ", json_encode($value), ": called $got, expected $want\n";
    }
}
echo "done\n";
?>
--EXPECT--
done
