--TEST--
pdo_duckdb: unchanged SQL render reuses the captured statement while parameter rewrites remain separate
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:') : new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$literal = str_repeat('shipment ? :ignored $1 ', 16384);
$len = strlen($literal);
$sql = "SELECT length('$literal'), sha256('$literal')";
$hash = hash('sha256', $literal);
unset($literal);
$before = memory_get_usage();
if (function_exists('memory_reset_peak_usage')) memory_reset_peak_usage();
$st = $db->prepare($sql);
// Input SQL is already retained. A copy of either entire render would exceed
// this bound by a large margin; PHP 8.1 lacks memory_reset_peak_usage().
if (function_exists('memory_reset_peak_usage') && memory_get_peak_usage() - $before > $len / 2) {
    throw new RuntimeException('Preparing unchanged SQL copied the statement');
}
unset($sql);
for ($i = 0; $i < 2; $i++) {
    $st->execute();
    if ($st->fetch(PDO::FETCH_NUM) !== [$len, $hash]) {
        throw new RuntimeException('Retained SQL changed');
    }
}
echo "unchanged SQL retained\n";
foreach ([
    ["SELECT length($$? :name \$1$$), CAST(:p AS INTEGER), CAST(:p AS INTEGER)", ['p' => 7], [10, 7, 7]],
    ["SELECT length('a''b ? :p'), CAST(? AS INTEGER)", [9], [8, 9]],
    ['SELECT CAST($1 AS INTEGER), CAST($1 AS INTEGER)', [11], [11, 11]],
    ['SELECT CAST($1 AS INTEGER), CAST($2 AS INTEGER)', [12, 13], [12, 13]],
    ["SELECT 1 /* :p ? \$1 */", [], [1]],
] as [$query, $params, $expected]) {
    $stmt = $db->prepare($query);
    unset($query);
    $stmt->execute($params);
    if ($stmt->fetch(PDO::FETCH_NUM) !== $expected) {
        throw new RuntimeException('Parameter or comment rendering changed');
    }
}
echo "placeholder and comment controls\n";
var_dump($db->query("SELECT ':foo ? \$1'")->fetchColumn());
?>
--EXPECT--
unchanged SQL retained
placeholder and comment controls
string(9) ":foo ? $1"
