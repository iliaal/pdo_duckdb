--TEST--
pdo_duckdb: native decimal collections use the flat leaf reader
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
if (!function_exists('proc_open')) die('skip proc_open() unavailable');
if (getenv('TEST_PHP_EXTRA_ARGS') === false) die('skip needs run-tests.php child arguments');
if (PHP_OS_FAMILY !== 'Linux') die('skip needs the glibc loader');
require __DIR__ . '/bound_symbols.inc';
if (!pdo_duckdb_symbols_called('pdd_bridge_value_to_c', "{'a': 'infinity'::DATE}", true)) {
    die('skip the loader does not log calls between the driver and its bridge');
}
?>
--FILE--
<?php
require __DIR__ . '/bound_symbols.inc';
foreach (['[1.23::DECIMAL(4,2), NULL, 0.01::DECIMAL(4,2)]',
          '[1.23::DECIMAL(38,2), NULL]::DECIMAL(38,2)[2]'] as $expr) {
    $got = pdo_duckdb_symbols_called('pdd_bridge_value_flat_decimal_data', $expr, true);
    if (!$got) throw new RuntimeException("Flat DECIMAL reader not reached: $expr");
}
echo "done\n";
?>
--EXPECT--
done
