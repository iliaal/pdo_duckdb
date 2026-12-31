--TEST--
pdo_duckdb: native BIT collections bypass slower leaf dispatch
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
if (!function_exists('proc_open')) die('skip proc_open unavailable');
if (getenv('TEST_PHP_EXTRA_ARGS') === false) die('skip needs run-tests.php child arguments');
if (PHP_OS_FAMILY !== 'Linux') die('skip needs glibc loader');
require __DIR__ . '/bound_symbols.inc';
if (!pdo_duckdb_symbols_called('pdd_bridge_value_flat_decimal_data', '[1.23::DECIMAL(4,2)]', true)) {
    die('skip loader does not log bridge dispatch');
}
?>
--FILE--
<?php
require __DIR__ . '/bound_symbols.inc';
foreach (["['101'::BIT, NULL, '00000000'::BIT]", "['101'::BIT, NULL]::BIT[2]"] as $expr) {
    if (pdo_duckdb_symbols_called('pdd_bridge_value_flat_decimal_data', $expr, true) !== 0) {
        throw new RuntimeException("BIT collection did not use the flat formatted reader: $expr");
    }
}
echo "flat BIT dispatch used\n";
?>
--EXPECT--
flat BIT dispatch used
