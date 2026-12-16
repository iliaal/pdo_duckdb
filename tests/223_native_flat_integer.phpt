--TEST--
pdo_duckdb: flat INTEGER lists and arrays retain nullable native values across chunks
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$sql = <<<'SQL'
WITH src AS (
  SELECT i, CASE i % 5 WHEN 0 THEN NULL WHEN 1 THEN '-2147483648'::INTEGER
    WHEN 2 THEN 2147483647 ELSE (i - 2000)::INTEGER END AS n
  FROM range(4099) t(i)
)
SELECT i, n, [n, i::INTEGER, NULL] AS samples, [NULL, n]::INTEGER[2] AS pair,
       [u] AS unsigned_control
FROM (SELECT i, n, (coalesce(n, 0)::BIGINT + 2147483648)::UINTEGER AS u FROM src)
SQL;
foreach ([false, true] as $unbuffered) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $unbuffered);
    $stmt = $db->query($sql);
    $seen = 0;
    while ($row = $stmt->fetch(PDO::FETCH_NUM)) {
        [$i, $n, $samples, $pair, $unsigned] = $row;
        $u = PHP_INT_SIZE >= 8 ? (int) (($n ?? 0) + 2147483648) :
            (($n ?? 0) < 0 ? (int) (($n ?? 0) + 2147483648) : sprintf('%.0f', ($n ?? 0) + 2147483648));
        if ($i !== $seen || $samples->type !== 'INTEGER[]'
            || $samples->value !== [$n, $i, null] || $pair->type !== 'INTEGER[2]'
            || $pair->value !== [null, $n] || $unsigned->type !== 'UINTEGER[]'
            || $unsigned->value !== [$u]) {
            throw new RuntimeException("Unexpected integer payload at row $seen");
        }
        $seen++;
    }
    printf("%s: %d rows\n", $unbuffered ? 'streamed' : 'buffered', $seen);
}
var_dump($db->query('SELECT []::INTEGER[]')->fetchColumn()->value);
?>
--EXPECT--
buffered: 4099 rows
streamed: 4099 rows
array(0) {
}
