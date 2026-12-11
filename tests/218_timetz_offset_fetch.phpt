--TEST--
pdo_duckdb: fetched TIMETZ offsets preserve PDO and engine-specific strings
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');

$values = <<<'SQL'
(1, TIMETZ '00:00:00+00'),
(2, TIMETZ '12:34:56+05'),
(3, TIMETZ '12:34:56-10'),
(4, TIMETZ '12:34:56-00:45'),
(5, TIMETZ '12:34:56.000120-00:00:12'),
(6, TIMETZ '12:34:56+15:59:59'),
(7, TIMETZ '12:34:56-15:59:59'),
(8, NULL::TIMETZ)
SQL;

$rows = $db->query("SELECT t, t::VARCHAR, [t], [t]::VARCHAR
    FROM (VALUES $values) AS shifts(id, t) ORDER BY id")->fetchAll(PDO::FETCH_NUM);
$expected = [
    '00:00:00+00', '12:34:56+05', '12:34:56-10',
    '12:34:56-00:45', '12:34:56.00012-00:00:12',
    '12:34:56+15:59:59', '12:34:56-15:59:59', null,
];
$castExpected = $expected;
// DuckDB 1.5 omits a zero minute field even when seconds are nonzero.
// Top-level PDO fetches and DuckDB 2.0 casts retain that field.
$version = $db->query('SELECT version()')->fetchColumn();
if (str_starts_with($version, 'v1.5.')) {
    $castExpected[4] = '12:34:56.00012-00:12';
}
if (count($rows) !== count($expected)) {
    throw new RuntimeException('Wrong row count: ' . count($rows));
}
foreach ($rows as $index => [$got, $cast, $nested, $nestedCast]) {
    $wantCast = $castExpected[$index];
    $wantNested = $wantCast === null ? '[NULL]' : "['$wantCast']";
    if ($got !== $expected[$index] || $cast !== $wantCast
            || $nested !== $wantNested || $nestedCast !== $wantNested) {
        throw new RuntimeException("Offset row $index: " . var_export($rows[$index], true));
    }
}
echo "All ", count($rows), " offset rows matched\n";
?>
--EXPECT--
All 8 offset rows matched
