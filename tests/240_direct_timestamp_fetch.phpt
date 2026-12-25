--TEST--
pdo_duckdb: timestamps of every precision fetch the same strings as CAST AS VARCHAR, alone and nested
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
require __DIR__ . '/duckdb_v2.inc';
$db = new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$db->exec("SET TimeZone='UTC'");

/* DuckDB 1.5 can store 1677-09-21 but not cast it to VARCHAR, so these compare
 * with literals. Reading a column keeps DuckDB from folding the expression. */
$nanos = [
    '-9223372036854775808' => '1677-09-21 00:12:43.145224192',
    '-9223286400000000001' => '1677-09-21 23:59:59.999999999',
    '-9223286400000000000' => '1677-09-22 00:00:00',
    '-86400000000001' => '1969-12-30 23:59:59.999999999',
    '-86400000000000' => '1969-12-31 00:00:00',
    '-86399999999999' => '1969-12-31 00:00:00.000000001',
    '-1' => '1969-12-31 23:59:59.999999999',
    '0' => '1970-01-01 00:00:00',
    '1' => '1970-01-01 00:00:00.000000001',
    '120000000' => '1970-01-01 00:00:00.12',
    '86399999999999' => '1970-01-01 23:59:59.999999999',
    '86400000000000' => '1970-01-02 00:00:00',
    '951782400000001000' => '2000-02-29 00:00:00.000001',
    '9223372036854775806' => '2262-04-11 23:47:16.854775806',
];
$types = ['TIMESTAMP_NS' => ''];
if (pdo_duckdb_v2_headers()) {
    $types['TIMESTAMPTZ_NS'] = '+00';
}
foreach ($types as $type => $suffix) {
    foreach ($nanos as $n => $want) {
        $db->exec("CREATE OR REPLACE TABLE t AS SELECT make_timestamp_ns(x::BIGINT)::$type AS v FROM (VALUES ('$n')) s(x)");
        $got = $db->query('SELECT v, [v] FROM t')->fetch(PDO::FETCH_NUM);
        $db->setAttribute(PDO::DUCKDB_ATTR_NATIVE_STRUCTURES, true);
        $got[] = $db->query('SELECT [v] FROM t')->fetchColumn()->value;
        $db->setAttribute(PDO::DUCKDB_ATTR_NATIVE_STRUCTURES, false);
        if ($got !== ["$want$suffix", "['$want$suffix']", ["$want$suffix"]]) {
            echo "$type $n: ", var_export($got, true), "\n";
        }
    }
}

$literals = ['infinity', '-infinity', '1969-12-31 23:59:59.999', '2026-01-02 03:04:05.120'];
$wide = ['0001-01-01 (BC)', '0001-01-01', '9999-12-31 23:59:59', '10000-01-01', '290308-12-22 (BC)', '294247-01-10 04:00:54'];
$types += ['TIMESTAMP' => '', 'TIMESTAMPTZ' => '', 'TIMESTAMP_S' => '', 'TIMESTAMP_MS' => ''];
foreach ($types as $type => $_) {
    $values = array_map(fn ($s) => "('$s'::$type)", str_ends_with($type, '_NS') ? $literals : [...$literals, ...$wide]);
    $db->exec("CREATE OR REPLACE TABLE t AS SELECT v FROM (VALUES " . implode(',', $values) . ") s(v)"
        . " UNION ALL SELECT CASE WHEN i % 17 = 0 THEN NULL ELSE make_timestamp((i - 2050) * 1130193077)::$type END FROM range(4099) r(i)");
    $rows = 0;
    foreach (['v', '[v, NULL, v]', 'array_value(v, v)', "{'at': v}", "MAP{'k': v}", 'MAP{coalesce(v, \'infinity\'): 1}',
        'union_value(at := v)', "[{'a': [v]}]"] as $shape) {
        foreach ($db->query("SELECT $shape, ($shape)::VARCHAR FROM t", PDO::FETCH_NUM) as [$got, $want]) {
            if ($got !== $want) {
                echo "$type $shape: ", var_export([$got, $want], true), "\n";
                break;
            }
            $rows++;
        }
    }
    $db->setAttribute(PDO::DUCKDB_ATTR_NATIVE_STRUCTURES, true);
    foreach ($db->query('SELECT v, [v, NULL], {\'at\': v} FROM t WHERE v IS NOT NULL', PDO::FETCH_NUM) as [$v, $list, $struct]) {
        if ($list->value !== [$v, null] || $struct->value !== ['at' => $v]) {
            echo "$type native: ", var_export([$v, $list, $struct], true), "\n";
            break;
        }
        $rows++;
    }
    $db->setAttribute(PDO::DUCKDB_ATTR_NATIVE_STRUCTURES, false);
    echo str_ends_with($type, 'TZ_NS') ? '' : "$type: $rows\n";
}
?>
--EXPECT--
TIMESTAMP_NS: 36685
TIMESTAMP: 36739
TIMESTAMPTZ: 36739
TIMESTAMP_S: 36739
TIMESTAMP_MS: 36739
