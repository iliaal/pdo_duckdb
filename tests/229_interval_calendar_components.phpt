--TEST--
PDO DuckDB scalar calendar intervals match engine text across independent component signs
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
$sql = <<<'SQL'
WITH inputs AS (
    SELECT m, d, u, to_months(m) + to_days(d) + to_microseconds(u) AS duration
    FROM (VALUES (-1200), (-25), (-13), (-12), (-11), (-1), (0),
                 (1), (11), (12), (13), (25), (1200)) a(m)
    CROSS JOIN (VALUES (-2), (-1), (0), (1), (2)) b(d)
    CROSS JOIN (VALUES (-90000000001), (-1000001), (0), (1000001), (90000000001)) c(u)
    UNION ALL
    SELECT -2147483648, 0, 0, to_months(CAST('-2147483648' AS INTEGER))
    UNION ALL
    SELECT 2147483647, 0, 0, to_months(2147483647)
    UNION ALL
    SELECT -1, -2147483648, 0, to_months(-1) + to_days(CAST('-2147483648' AS INTEGER))
    UNION ALL
    SELECT 1, 2147483647, 0, to_months(1) + to_days(2147483647)
    UNION ALL
    SELECT NULL, NULL, NULL, NULL
)
SELECT duration, CAST(duration AS VARCHAR) AS expected
FROM inputs ORDER BY m NULLS LAST, d, u
SQL;
foreach ([false, true] as $stringify) {
    $db->setAttribute(PDO::ATTR_STRINGIFY_FETCHES, $stringify);
    $rows = $db->query($sql)->fetchAll(PDO::FETCH_NUM);
    if (count($rows) !== 330) {
        throw new RuntimeException('unexpected number of interval rows');
    }
    foreach ($rows as [$got, $expected]) {
        if ($got !== $expected) {
            throw new RuntimeException(var_export([$got, $expected], true));
        }
    }
    var_dump(end($rows) === [null, null]);
}
?>
--EXPECT--
bool(true)
bool(true)
