--TEST--
pdo_duckdb: native structured fetches read scalar leaves without building DuckDB value objects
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
$leaves = ["1::UBIGINT", "1::HUGEINT", "1::UHUGEINT", "1.5::DECIMAL(4,2)", "1.5::DECIMAL(38,2)", "DATE '2020-01-01'",
    "TIME '10:00:00'", "'10:00:00'::TIME_NS", "'10:00:00+02'::TIMETZ", "INTERVAL 3 DAY", "uuid()", "'101'::BIT",
    "1.5::FLOAT", "1.5::DOUBLE"];
$cases = array_fill_keys($leaves, 0) + ["'infinity'::DATE" => 1, "DATE '0001-01-01 (BC)'" => 1];
foreach ($cases as $leaf => $want) {
    $got = pdo_duckdb_symbols_called('pdd_bridge_value_to_c', "{'a': $leaf}", true);
    if ($got !== $want) {
        echo "$leaf built $got value objects, expected $want\n";
    }
}
echo "done\n";
?>
--EXPECT--
done
