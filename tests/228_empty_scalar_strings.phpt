--TEST--
PDO DuckDB reuses empty scalar VARCHAR and BLOB strings without changing their values
--EXTENSIONS--
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
$sql = "SELECT * FROM (VALUES
    (1, '', from_hex('')), (2, NULL, NULL), (3, '0', from_hex('00')),
    (4, 'on hold', from_hex('004102')), (5, 'Out for delivery', from_hex('000102030405060708090a0b0c'))
) AS t(id, note, metadata) ORDER BY id";
$expected = [
    [1, '', ''], [2, null, null], [3, '0', "\0"],
    [4, 'on hold', "\0A\2"], [5, 'Out for delivery', hex2bin('000102030405060708090a0b0c')],
];
$rows = $db->query($sql)->fetchAll(PDO::FETCH_NUM);
var_dump($rows === $expected);
$db->setAttribute(PDO::ATTR_STRINGIFY_FETCHES, true);
foreach ($expected as &$row) {
    $row[0] = (string) $row[0];
}
unset($row);
var_dump($db->query($sql)->fetchAll(PDO::FETCH_NUM) === $expected);
$db->setAttribute(PDO::ATTR_STRINGIFY_FETCHES, false);

function fetchStrings(PDO $db, bool $empty): array {
    $text = $empty ? '' : 'x';
    $hex = $empty ? '' : '00';
    $stmt = $db->query("SELECT '$text' AS note, from_hex('$hex') AS metadata FROM range(4096)");
    $before = memory_get_usage();
    $rows = $stmt->fetchAll(PDO::FETCH_NUM);
    return [$rows, memory_get_usage() - $before];
}
[$full, $fullBytes] = fetchStrings($db, false);
[$empty, $emptyBytes] = fetchStrings($db, true);
var_dump(count($full) === 4096 && count($empty) === 4096);
var_dump($full[4095] === ['x', "\0"] && $empty[4095] === ['', '']);
// Sanitizer builds with USE_ZEND_ALLOC=0 do not report PHP heap usage.
var_dump(memory_get_usage() === 0 || $fullBytes - $emptyBytes >= 4096 * 2 * 8);
$empty[0][0] .= 'changed';
var_dump($empty[0] === ['changed', ''] && $empty[1] === ['', '']);
?>
--EXPECT--
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
