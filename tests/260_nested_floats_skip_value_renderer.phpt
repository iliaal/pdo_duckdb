--TEST--
pdo_duckdb: nested FLOAT and DOUBLE leaves are fetched without building a DuckDB value
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
if (!function_exists('proc_open')) die('skip proc_open() unavailable');
if (getenv('TEST_PHP_EXTRA_ARGS') === false) die('skip needs run-tests.php child arguments');
if (PHP_OS_FAMILY !== 'Linux') die('skip needs the glibc loader');
require __DIR__ . '/bound_symbols.inc';
if (!pdo_duckdb_symbols_called('pdd_bridge_value_from_vector', "['infinity'::DATE]", false)) {
    die('skip the loader does not log calls between the driver and its bridge');
}
?>
--FILE--
<?php
require __DIR__ . '/bound_symbols.inc';
$symbols = 'pdd_bridge_value_from_vector|duckdb_create_|duckdb_get_varchar';
foreach (['1.5::FLOAT', '0.12345678901234567::DOUBLE', "'nan'::DOUBLE"] as $leaf) {
    foreach (["[$leaf]", "{'a': $leaf}", "MAP {1: $leaf}", "[$leaf]::DOUBLE[1]"] as $expr) {
        $got = pdo_duckdb_symbols_called($symbols, $expr, false);
        if ($got !== 0) {
            echo "$expr called $got value functions\n";
        }
    }
}
/* A BIT field sends the whole struct to DuckDB's value renderer. */
echo pdo_duckdb_symbols_called($symbols, "{'a': 1.5::DOUBLE, 'b': '101'::BIT}", false), "\n";
?>
--EXPECT--
1
