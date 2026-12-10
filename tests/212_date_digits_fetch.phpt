--TEST--
pdo_duckdb: fixed-width date digits preserve scalar calendar and timestamp strings
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');
$db->exec("SET TimeZone = 'UTC'");

foreach (['DATE', 'TIMESTAMP', 'TIMESTAMPTZ'] as $type) {
    $cases = [
        '0001-01-09', '0099-09-01', '0999-10-11', '1000-12-31',
        '2024-02-29', '9999-09-08', '10000-01-02', '200000-11-30',
        '0001-01-01 (BC)', 'infinity', '-infinity', null,
    ];
    foreach ($cases as $date) {
        $literal = $date;
        if ($type !== 'DATE' && $date !== null && preg_match('/^\d+[-]\d+[-]\d+$/D', $date)) {
            $literal .= ' 01:02:03.004' . ($type === 'TIMESTAMPTZ' ? '+00' : '');
        }
        $sql = $date === null ? "CAST(NULL AS $type)" : "$type '$literal'";
        [$actual, $expected] = $db->query("SELECT $sql, CAST($sql AS VARCHAR)")->fetch(PDO::FETCH_NUM);
        if ($actual !== $expected) {
            throw new RuntimeException($sql . ': ' . json_encode([$actual, $expected]));
        }
    }
    printf("%s: %d matching calendar values\n", $type, count($cases));
}
?>
--EXPECT--
DATE: 12 matching calendar values
TIMESTAMP: 12 matching calendar values
TIMESTAMPTZ: 12 matching calendar values
