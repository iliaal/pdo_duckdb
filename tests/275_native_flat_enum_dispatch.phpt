--TEST--
pdo_duckdb: flat native ENUM collections bypass generic value reconstruction
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
if (!function_exists('proc_open')) die('skip proc_open unavailable');
if (getenv('TEST_PHP_EXTRA_ARGS') === false) die('skip needs run-tests.php child arguments');
if (PHP_OS_FAMILY !== 'Linux') die('skip needs glibc loader');
require __DIR__ . '/bound_symbols.inc';
if (!pdo_duckdb_symbols_called('pdd_bridge_value_flat_string_data', "['ready'::VARCHAR]", true)) {
    die('skip loader does not log bridge dispatch');
}
?>
--FILE--
<?php
require __DIR__ . '/bound_symbols.inc';
foreach (["['ready'::ENUM('ready','held'), NULL, 'held'::ENUM('ready','held')]",
          "['ready', NULL]::ENUM('ready','held')[2]"] as $expr) {
    if (pdo_duckdb_symbols_called('pdd_bridge_value_flat_enum_data', $expr, true) === 0
        || pdo_duckdb_symbols_called('pdd_bridge_value_flat_string_data', $expr, true) !== 0) {
        throw new RuntimeException("ENUM did not use the flat dictionary reader: $expr");
    }
}
echo "flat ENUM dispatch used\n";
?>
--EXPECT--
flat ENUM dispatch used
