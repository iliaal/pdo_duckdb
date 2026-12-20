--TEST--
pdo_duckdb: flat TINYINT and UTINYINT collections preserve signedness and nulls across chunks
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$sql = <<<'SQL'
WITH sample AS (
  SELECT i, CASE WHEN i % 13 = 0 THEN NULL ELSE (i % 256 - 128)::TINYINT END AS s,
         CASE WHEN i % 11 = 0 THEN NULL ELSE (i % 256)::UTINYINT END AS u
  FROM range(4099) t(i)
)
SELECT i, [s, (-128)::TINYINT, 127::TINYINT, NULL] AS signed_list,
       [NULL, s]::TINYINT[2] AS signed_pair,
       [u, 255::UTINYINT, 0::UTINYINT, NULL] AS unsigned_list,
       [NULL, u]::UTINYINT[2] AS unsigned_pair,
       [s::SMALLINT] AS small_control, [u::FLOAT] AS float_control
FROM sample
SQL;
foreach ([false, true] as $unbuffered) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $unbuffered);
    $stmt = $db->query($sql);
    $seen = 0;
    while ($row = $stmt->fetch(PDO::FETCH_NUM)) {
        [$i, $sl, $sa, $ul, $ua, $small, $float] = $row;
        $s = $i % 13 === 0 ? null : $i % 256 - 128;
        $u = $i % 11 === 0 ? null : $i % 256;
        if ($i !== $seen || $sl->type !== 'TINYINT[]' || $sl->value !== [$s, -128, 127, null]
            || $sa->type !== 'TINYINT[2]' || $sa->value !== [null, $s]
            || $ul->type !== 'UTINYINT[]' || $ul->value !== [$u, 255, 0, null]
            || $ua->type !== 'UTINYINT[2]' || $ua->value !== [null, $u]
            || $small->value !== [$s] || $float->value !== [$u === null ? null : (float)$u]) {
            throw new RuntimeException("Unexpected byte-sized integer payload at row $seen");
        }
        ++$seen;
    }
    printf("%s: %d rows\n", $unbuffered ? 'streamed' : 'buffered', $seen);
}
var_dump($db->query('SELECT []::UTINYINT[]')->fetchColumn()->value);
?>
--EXPECT--
buffered: 4099 rows
streamed: 4099 rows
array(0) {
}
