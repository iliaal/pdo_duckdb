--TEST--
pdo_duckdb: UUID fetches preserve zero padding, word order and nested rendering
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');
$sql = "WITH input AS (SELECT CAST(? AS UUID) AS u)
    SELECT u, [u, NULL::UUID], {'u': u},
           CAST([u, NULL::UUID] AS VARCHAR), CAST({'u': u} AS VARCHAR) FROM input";
$stmt = $db->prepare($sql);
$cases = [
    '00000000-0000-0000-0000-000000000000',
    '00000000-0000-0001-0002-000000000003',
    '0123ABCD-4567-89EF-1234-567890ABCDEF',
    '7fffffff-ffff-ffff-ffff-ffffffffffff',
    '80000000-0000-0000-0000-000000000000',
    'ffffffff-ffff-ffff-ffff-ffffffffffff',
];
foreach ($cases as $input) {
    $expected = strtolower($input);
    $stmt->execute([$input]);
    [$actual, $list, $struct, $engineList, $engineStruct] = $stmt->fetch(PDO::FETCH_NUM);
    if ($actual !== $expected || $list !== "[$expected, NULL]"
        || $list !== $engineList || $struct !== $engineStruct) {
        throw new RuntimeException("UUID format mismatch for $input");
    }
}

$db->setAttribute(PDO::DUCKDB_ATTR_NATIVE_STRUCTURES, true);
$native = $db->prepare("SELECT [CAST(? AS UUID), NULL::UUID]");
$native->execute([$cases[2]]);
$wrapper = $native->fetchColumn();
if ($wrapper->type !== "UUID[]" || $wrapper->value !== [strtolower($cases[2]), null]) {
    throw new RuntimeException("Native UUID payload changed");
}
echo "OK\n";
?>
--EXPECT--
OK
