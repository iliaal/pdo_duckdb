--TEST--
pdo_duckdb: nested BLOB, BIT, INTERVAL, TIMETZ, TIME_NS and ENUM leaves are fetched without building a DuckDB value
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
require __DIR__ . '/duckdb_v2.inc';
$cases = [
    "'a\\x00b'::BLOB" => 0,
    "'101'::BIT" => 0,
    "INTERVAL '3 days 04:05:06'" => 0,
    "'10:00:00+02'::TIMETZ" => 0,
    "'10:00:00+05:30:15'::TIMETZ" => 0,
    /* DuckDB 1.5 writes this offset its own way, +09:01. */
    "'10:00:00+09:00:01'::TIMETZ" => pdo_duckdb_v2_headers() ? 0 : 1,
    "'10:00:00.5'::TIME_NS" => 0,
    "'a'::ENUM ('a', 'b')" => 0,
    "'w1'::e1024" => 0,
    /* DuckDB's value renderer still handles these. */
    "'w1'::e1025" => 1,
    "'24:00:00'::TIME_NS" => 1,
];
$setup = '';
foreach ([1024, 1025] as $n) {
    $setup .= "CREATE TYPE e$n AS ENUM (SELECT 'w' || i FROM range($n) t(i));";
}
foreach ($cases as $leaf => $want) {
    foreach (["[$leaf]", "{'a': $leaf}", "MAP {1: $leaf}"] as $expr) {
        $got = pdo_duckdb_symbols_called('pdd_bridge_value_from_vector', $expr, false, $setup);
        if ($got !== $want) {
            echo "$expr built $got values, expected $want\n";
        }
    }
}
echo "done\n";
?>
--EXPECT--
done
