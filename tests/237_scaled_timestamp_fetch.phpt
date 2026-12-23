--TEST--
pdo_duckdb: scalar second and millisecond timestamp fetches preserve canonical strings across chunks and fallbacks
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');
foreach ([false, true] as $unbuffered) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $unbuffered);
    $db->setAttribute(PDO::DUCKDB_ATTR_NATIVE_STRUCTURES, true);
    $sql = <<<'SQL'
WITH sample AS (
    SELECT i,
           CASE WHEN i%17=0 THEN NULL ELSE make_timestamp((i-2050)*1130193) END AS t
    FROM range(4099) r(i)
), casts AS (
    SELECT i,t::TIMESTAMP_S AS ts,t::TIMESTAMP_MS AS tm FROM sample
)
SELECT i,ts,tm,ts::VARCHAR,tm::VARCHAR,[ts] AS ns,[tm] AS nm FROM casts
SQL;
    $stmt = $db->query($sql);
    $seen = 0;
    while ($row = $stmt->fetch(PDO::FETCH_NUM)) {
        [$i, $s, $m, $wantS, $wantM, $nestedS, $nestedM] = $row;
        if ($i !== $seen || $s !== $wantS || $m !== $wantM || $nestedS->value !== [$s] || $nestedM->value !== [$m]) {
            throw new RuntimeException("timestamp mismatch at $seen");
        }
        ++$seen;
    }
    printf("%s: %d rows\n", $unbuffered ? 'streamed' : 'buffered', $seen);
}
foreach (['TIMESTAMP_S', 'TIMESTAMP_MS'] as $type) {
    foreach (['1970-01-01 00:00:00', '1969-12-31 23:59:59.999', '1970-01-01 00:00:00.001',
        '2000-02-29 00:00:00.123', '1900-03-01 23:59:59.900', '0001-01-01 00:00:00',
        '0001-01-01 (BC)', '10000-01-01 00:00:00', '294247-01-10 04:00:54',
        'infinity', '-infinity'] as $literal) {
        $expr = 'CAST(' . $db->quote($literal) . " AS $type)";
        [$got, $want] = $db->query("SELECT $expr, ($expr)::VARCHAR")->fetch(PDO::FETCH_NUM);
        if ($got !== $want) throw new RuntimeException("$type $literal differs: $got vs $want");
    }
    echo "$type: boundaries match\n";
}
?>
--EXPECT--
buffered: 4099 rows
streamed: 4099 rows
TIMESTAMP_S: boundaries match
TIMESTAMP_MS: boundaries match
