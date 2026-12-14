--TEST--
pdo_duckdb: nested decimal list and array strings retain scale and nulls
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');
$cases = [
    'smallint list' => "[-9.876, NULL, 0.001, 1.200]::DECIMAL(4,3)[]",
    'integer array' => "[-9999999.99, 0, NULL, 1.20]::DECIMAL(9,2)[4]",
    'bigint list' => "[9999999999999999.99, -0.01, NULL, 0]::DECIMAL(18,2)[]",
    'scale zero' => "[NULL, -123, 0, 999]::DECIMAL(8,0)[]",
    'wide array' => "[CAST('-999999999999999999999999999999999999.99' AS DECIMAL(38,2)), NULL]::DECIMAL(38,2)[2]",
    'wide sign carry' => "[CAST('-18446744073709551616' AS DECIMAL(38,0)),
        CAST('18446744073709551616' AS DECIMAL(38,0)), NULL, 0]::DECIMAL(38,0)[]",
    'wide fractional struct' => "{'amount': CAST('-0.00000000000000000000000000000000000001' AS DECIMAL(38,38))}",
    'wide map' => "MAP(
        [CAST('18446744073709551616' AS DECIMAL(38,0)), 0::DECIMAL(38,0)],
        [NULL, CAST('-999999999999999999999999999999.99999999' AS DECIMAL(38,8))]
    )",
    'wide union' => "CAST(union_value(amount := CAST('-123456789012345678901.123456' AS DECIMAL(38,6)))
        AS UNION(amount DECIMAL(38,6), units INTEGER))",
    'empty list' => "[]::DECIMAL(12,2)[]",
    'nested list' => "[[0.01, NULL], [], [-0.02]]::DECIMAL(12,2)[][]",
    'struct sibling' => "{'unit': -0.50::DECIMAL(8,2), 'amounts': [1.25, NULL]::DECIMAL(12,2)[]}",
    'map sibling' => "MAP {1: 1.20::DECIMAL(8,2), 2: NULL::DECIMAL(8,2)}",
];
foreach ($cases as $label => $expr) {
    [$actual, $expected] = $db->query("SELECT $expr, CAST($expr AS VARCHAR)")->fetch(PDO::FETCH_NUM);
    if ($actual !== $expected) {
        throw new RuntimeException("$label: $actual != $expected");
    }
    echo "$label OK\n";
}

$db->exec("CREATE TABLE ledger AS SELECT i,
    CASE WHEN i % 17 = 0 THEN NULL
         ELSE [CAST(i * 0.01 AS DECIMAL(12,2)), NULL, CAST(-i * 0.01 AS DECIMAL(12,2))]
    END AS amounts FROM range(160) rows(i)");
$stmt = $db->prepare("SELECT amounts, CAST(amounts AS VARCHAR) FROM ledger WHERE i >= ? ORDER BY i");
foreach ([0, 31, 65] as $start) {
    $stmt->execute([$start]);
    $rows = $stmt->fetchAll(PDO::FETCH_NUM);
    if (count($rows) !== 160 - $start) {
        throw new RuntimeException('missing rows');
    }
    foreach ($rows as [$actual, $expected]) {
        if ($actual !== $expected) {
            throw new RuntimeException('incorrect result after reexecution');
        }
    }
}
echo "shifted offsets and reexecution OK\n";
?>
--EXPECT--
smallint list OK
integer array OK
bigint list OK
scale zero OK
wide array OK
wide sign carry OK
wide fractional struct OK
wide map OK
wide union OK
empty list OK
nested list OK
struct sibling OK
map sibling OK
shifted offsets and reexecution OK
