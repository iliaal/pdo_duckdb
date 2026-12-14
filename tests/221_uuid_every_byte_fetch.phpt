--TEST--
pdo_duckdb: UUID fetches render every byte value in every byte position
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');
// Row b sets byte i of the UUID to (b + i) % 256, so each of the 16 byte
// positions takes all 256 values across the rows.
$hex = [];
for ($b = 0; $b < 256; $b++) {
    $bytes = '';
    for ($i = 0; $i < 16; $i++) {
        $bytes .= chr(($b + $i) % 256);
    }
    $h = bin2hex($bytes);
    $hex[] = substr($h, 0, 8) . '-' . substr($h, 8, 4) . '-' . substr($h, 12, 4)
        . '-' . substr($h, 16, 4) . '-' . substr($h, 20);
}
$values = implode(', ', array_map(fn($u) => "('$u')", $hex));
$rows = $db->query("SELECT CAST(u AS UUID) AS id, [CAST(u AS UUID)],
    CAST(CAST(u AS UUID) AS VARCHAR), CAST([CAST(u AS UUID)] AS VARCHAR)
    FROM (VALUES $values) t(u)")->fetchAll(PDO::FETCH_NUM);
$bad = 0;
foreach ($rows as $n => [$id, $list, $engine, $engineList]) {
    if ($id !== $hex[$n] || $id !== $engine || $list !== $engineList) {
        $bad++;
        echo "row $n: $id $list\n";
    }
}
echo count($rows), " rows, $bad mismatched\n";
?>
--EXPECT--
256 rows, 0 mismatched
