--TEST--
pdo_duckdb: fetched TIMETZ offsets match the canonical strings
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
if (count($rows) !== count($expected)) {
    throw new RuntimeException('Wrong row count: ' . count($rows));
}
foreach ($rows as $index => [$got, $cast, $nested, $nestedCast]) {
    if ($got !== $expected[$index] || $cast !== $expected[$index] || $nested !== $nestedCast) {
        throw new RuntimeException("Offset row $index: " . var_export($rows[$index], true));
    }
}
echo "All ", count($rows), " offset rows matched\n";
?>
--EXPECT--
All 8 offset rows matched
