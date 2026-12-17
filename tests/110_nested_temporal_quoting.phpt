--TEST--
pdo_duckdb: nested scalar leaves quote exactly like CAST(... AS VARCHAR)
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
require __DIR__ . '/duckdb_v2.inc';
$db = new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);

$cases = [
    "[TIMESTAMP '2020-01-01 10:00:00']",
    "{'t': TIME '12:00:00'}",
    "MAP {TIME '01:02:03': TIMESTAMP '2020-01-01 00:00:00.5'}",
    "[[TIME '24:00:00', NULL]]",
    "[DATE '2020-01-01', DATE '0044-03-15 (BC)', DATE 'infinity']",
    "[TIMESTAMP 'infinity', TIMESTAMP '-infinity']",
    "[TIMESTAMP '2020-01-01 10:00:00', TIMESTAMP '2020-01-01 11:00:00']::TIMESTAMP[2]",
    "[[TIME '12:00:00']::TIME[1]]",
    "[union_value(t := TIME '12:00:00')::UNION(n INTEGER, t TIME)]",
    "{'u': union_value(t := TIMESTAMP '2020-01-01 10:00:00')::UNION(n INTEGER, t TIMESTAMP)}",
    "MAP {union_value(t := 'a:b')::UNION(n INTEGER, t VARCHAR): union_value(t := TIME '01:02:03')::UNION(n INTEGER, t TIME)}",
    "[union_value(t := 'a:b')::UNION(n INTEGER, t VARCHAR)]::UNION(n INTEGER, t VARCHAR)[1]",
    "[union_value(l := [TIME '12:00:00'])::UNION(n INTEGER, l TIME[]), union_value(n := NULL)::UNION(n INTEGER, l TIME[])]",
    "[{'v': 1::VARIANT, 'u': union_value(t := TIME '12:00:00')::UNION(n INTEGER, t TIME)}]",
];
$expected = [
    "['2020-01-01 10:00:00']",
    "{'t': '12:00:00'}",
    "{'01:02:03'='2020-01-01 00:00:00.5'}",
    "[['24:00:00', NULL]]",
    "[2020-01-01, '0044-03-15 (BC)', infinity]",
    "[infinity, -infinity]",
    "[2020-01-01 10:00:00, 2020-01-01 11:00:00]",
    "[[12:00:00]]",
    "[12:00:00]",
    "{'u': 2020-01-01 10:00:00}",
    "{a:b=01:02:03}",
    "[a:b]",
    "[['12:00:00'], NULL]",
    "[{'v': 1, 'u': 12:00:00}]",
];
if (pdo_duckdb_v2_headers()) {
    $expected[6] = "['2020-01-01 10:00:00', '2020-01-01 11:00:00']";
    $expected[7] = "[['12:00:00']]";
}
// DuckDB 2.0.1 quotes a scalar UNION member inside a container like any other leaf.
if (version_compare(ltrim($db->query('SELECT version()')->fetchColumn(), 'v'), '2.0.1', '>=')) {
    $expected[8] = "['12:00:00']";
    $expected[9] = "{'u': '2020-01-01 10:00:00'}";
    $expected[10] = "{'a:b'='01:02:03'}";
    $expected[11] = "['a:b']";
    $expected[13] = "[{'v': 1, 'u': '12:00:00'}]";
}
foreach ($cases as $i => $expr) {
    $row = $db->query("SELECT $expr AS got, CAST($expr AS VARCHAR) AS want")->fetch(PDO::FETCH_ASSOC);
    if ($row['got'] !== $expected[$i] || $row['got'] !== $row['want']) {
        throw new RuntimeException("$expr: " . json_encode($row));
    }
    echo 'literal ', $i + 1, ": canonical\n";
}

$gen = [
    'DATE' => "DATE '1970-01-01' + ((i * 2654435761) % 4000000000 - 2000000000)::INTEGER",
    'TIMESTAMP' => "make_timestamp(((i * 2654435761 * 40503) % 18000000000000 - 9000000000000) * 1000000 + (i * 7919) % 1000000)",
    'TIME' => "TIME '00:00:00' + to_microseconds((i * 2654435761) % 86400000000)",
    'TIME_NS' => "'00:00:00.' || lpad(((i * 7919) % 1000000000)::VARCHAR, 9, '0')",
    'TIMESTAMP_S' => "make_timestamp((i * 2654435761) % 18000000000000000 - 9000000000000000)",
    'TIMESTAMP_MS' => "make_timestamp((i * 2654435761) % 18000000000000000 - 9000000000000000)",
    'TIMESTAMP_NS' => "make_timestamp_ns((i * 2654435761) % 18000000000000000 - 9000000000000000)",
    'VARCHAR' => "CASE WHEN i <= 127 THEN 'a' || chr(i::INTEGER) || 'b'"
        . " WHEN i <= 254 THEN chr((i - 127)::INTEGER) || 'text'"
        . " WHEN i <= 381 THEN 'text' || chr((i - 254)::INTEGER)"
        . " ELSE CASE i % 8 WHEN 0 THEN '' WHEN 1 THEN 'NULL' WHEN 2 THEN 'a,b' WHEN 3 THEN 'a b'"
        . " WHEN 4 THEN 'a' || chr(39) || 'b' WHEN 5 THEN 'a' || chr(92) || 'b'"
        . " WHEN 6 THEN '[' || i::VARCHAR || ']' ELSE 'plain' || i::VARCHAR END END",
];
$shapes = [
    'list' => "[x, NULL]",
    'struct' => "{'a': x, 'b': [x]}",
    'map_key' => "MAP([x], [i])",
    'map_value' => "MAP([i], [x])",
    'array' => "[x]::%s[1]",
    'union' => "[union_value(t := x)::UNION(n INTEGER, t %s)]",
];
foreach ($gen as $type => $g) {
    foreach ($shapes as $name => $shape) {
        $expr = sprintf($shape, $type);
        $rows = $db->query(
            "SELECT $expr AS got, CAST($expr AS VARCHAR) AS want "
            . "FROM (SELECT ($g)::$type AS x, i FROM range(1, 501) r(i))"
        )->fetchAll(PDO::FETCH_NUM);
        $bad = 0;
        foreach ($rows as $r) {
            $bad += $r[0] !== $r[1];
        }
        printf("%s %s: %d rows, %d mismatches\n", $type, $name, count($rows), $bad);
    }
}
// Check spans immediately before, at and after the bounded append size.
$sql = <<<'SQL'
WITH v AS (
    SELECT repeat('a', n::INTEGER) || chr(39) || chr(92) || 'café, tail' AS x
    FROM range(4095, 4098) r(n)
)
SELECT [x, 'plain'] AS got_list, CAST([x, 'plain'] AS VARCHAR) AS want_list,
       map([x], [x]) AS got_map, CAST(map([x], [x]) AS VARCHAR) AS want_map
FROM v
SQL;
$longMatches = true;
foreach ($db->query($sql)->fetchAll(PDO::FETCH_NUM) as [$gotList, $wantList, $gotMap, $wantMap]) {
    $longMatches = $longMatches && $gotList === $wantList && $gotMap === $wantMap;
}
echo 'long escaped list and map: ', $longMatches ? "canonical\n" : "MISMATCH\n";

// Quoted labels can contain no escapes, either escape byte, or an embedded NUL.
$sql = <<<'SQL'
WITH v AS (
    SELECT '(dock) ' || repeat('x', n - 8) || replace(t, 'N', chr(0)) AS x
    FROM (VALUES (31), (32), (100), (4096), (4097)) AS lengths(n)
    CROSS JOIN (VALUES ('a'), (chr(39)), (chr(92)), ('N')) AS tails(t)
)
SELECT [x] AS got_list, CAST([x] AS VARCHAR) AS want_list,
       map([x], [x]) AS got_map, CAST(map([x], [x]) AS VARCHAR) AS want_map,
       {'label': x} AS got_struct, CAST({'label': x} AS VARCHAR) AS want_struct
FROM v
SQL;
$matches = 0;
foreach ($db->query($sql)->fetchAll(PDO::FETCH_NUM) as [$list, $wantList, $map, $wantMap, $struct, $wantStruct]) {
    $matches += $list === $wantList && $map === $wantMap && $struct === $wantStruct;
}
echo "$matches quoted label rows match DuckDB\n";
?>
--EXPECT--
literal 1: canonical
literal 2: canonical
literal 3: canonical
literal 4: canonical
literal 5: canonical
literal 6: canonical
literal 7: canonical
literal 8: canonical
literal 9: canonical
literal 10: canonical
literal 11: canonical
literal 12: canonical
literal 13: canonical
literal 14: canonical
DATE list: 500 rows, 0 mismatches
DATE struct: 500 rows, 0 mismatches
DATE map_key: 500 rows, 0 mismatches
DATE map_value: 500 rows, 0 mismatches
DATE array: 500 rows, 0 mismatches
DATE union: 500 rows, 0 mismatches
TIMESTAMP list: 500 rows, 0 mismatches
TIMESTAMP struct: 500 rows, 0 mismatches
TIMESTAMP map_key: 500 rows, 0 mismatches
TIMESTAMP map_value: 500 rows, 0 mismatches
TIMESTAMP array: 500 rows, 0 mismatches
TIMESTAMP union: 500 rows, 0 mismatches
TIME list: 500 rows, 0 mismatches
TIME struct: 500 rows, 0 mismatches
TIME map_key: 500 rows, 0 mismatches
TIME map_value: 500 rows, 0 mismatches
TIME array: 500 rows, 0 mismatches
TIME union: 500 rows, 0 mismatches
TIME_NS list: 500 rows, 0 mismatches
TIME_NS struct: 500 rows, 0 mismatches
TIME_NS map_key: 500 rows, 0 mismatches
TIME_NS map_value: 500 rows, 0 mismatches
TIME_NS array: 500 rows, 0 mismatches
TIME_NS union: 500 rows, 0 mismatches
TIMESTAMP_S list: 500 rows, 0 mismatches
TIMESTAMP_S struct: 500 rows, 0 mismatches
TIMESTAMP_S map_key: 500 rows, 0 mismatches
TIMESTAMP_S map_value: 500 rows, 0 mismatches
TIMESTAMP_S array: 500 rows, 0 mismatches
TIMESTAMP_S union: 500 rows, 0 mismatches
TIMESTAMP_MS list: 500 rows, 0 mismatches
TIMESTAMP_MS struct: 500 rows, 0 mismatches
TIMESTAMP_MS map_key: 500 rows, 0 mismatches
TIMESTAMP_MS map_value: 500 rows, 0 mismatches
TIMESTAMP_MS array: 500 rows, 0 mismatches
TIMESTAMP_MS union: 500 rows, 0 mismatches
TIMESTAMP_NS list: 500 rows, 0 mismatches
TIMESTAMP_NS struct: 500 rows, 0 mismatches
TIMESTAMP_NS map_key: 500 rows, 0 mismatches
TIMESTAMP_NS map_value: 500 rows, 0 mismatches
TIMESTAMP_NS array: 500 rows, 0 mismatches
TIMESTAMP_NS union: 500 rows, 0 mismatches
VARCHAR list: 500 rows, 0 mismatches
VARCHAR struct: 500 rows, 0 mismatches
VARCHAR map_key: 500 rows, 0 mismatches
VARCHAR map_value: 500 rows, 0 mismatches
VARCHAR array: 500 rows, 0 mismatches
VARCHAR union: 500 rows, 0 mismatches
long escaped list and map: canonical
20 quoted label rows match DuckDB
