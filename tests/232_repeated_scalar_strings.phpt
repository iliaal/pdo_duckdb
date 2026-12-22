--TEST--
PDO DuckDB reuses bounded repeated scalar VARCHAR and BLOB strings independently of row lifetime
--EXTENSIONS--
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);

function check(bool $ok): void {
    if (!$ok) throw new RuntimeException('unexpected repeated scalar value');
}

function fetchRows(PDO $db, bool $unique, int $length): array {
    $text = $unique ? "lpad(i::VARCHAR, $length, '0')" : "repeat('x', $length)";
    $hex = $unique ? "lpad(to_hex(i), " . (2 * $length) . ", '0')" : "repeat('00', $length)";
    $stmt = $db->query("SELECT $text AS note, from_hex($hex) AS metadata FROM range(4096) t(i)");
    $before = memory_get_usage();
    $rows = $stmt->fetchAll(PDO::FETCH_NUM);
    return [$rows, memory_get_usage() - $before];
}

foreach ([7, 8, 64, 65] as $length) {
    [$unique, $uniqueBytes] = fetchRows($db, true, $length);
    [$repeated, $repeatedBytes] = fetchRows($db, false, $length);
    $expected = [str_repeat('x', $length), str_repeat("\0", $length)];
    check($repeated[0] === $expected && $repeated[4095] === $expected);
    check($unique[0] !== $unique[4095]);
    // ASan builds using USE_ZEND_ALLOC=0 do not expose PHP heap usage.
    if (memory_get_usage() !== 0) {
        if ($length >= 8 && $length <= 64) {
            check($uniqueBytes - $repeatedBytes >= 4096 * 2 * 16);
        } else {
            check(abs($uniqueBytes - $repeatedBytes) < 4096 * 2 * 8);
        }
    }
    $repeated[0][0][0] = 'y';
    $repeated[0][1][0] = "\xff";
    check($repeated[1] === $expected);
    unset($unique, $repeated);
}

// Same-length unequal strings and then a shorter exact prefix.
foreach ([
    ["delivery A", "delivery B"],
    ["delivery ABC", "delivery AB"],
] as [$first, $second]) {
    $s = $db->query("SELECT col FROM (VALUES (1, '$first'), (2, '$second')) t(id,col) ORDER BY id");
    check($s->fetchAll(PDO::FETCH_COLUMN) === [$first, $second]);
}

$sql = "SELECT * FROM (VALUES
 (1, 'same ABCDEFG', from_hex('00112233445566778899'), 'collision one', 'other text', 'first slot'),
 (2, 'same ABCDEFG', from_hex('00112233445566778899'), 'collision two', 'different!', 'first slot'),
 (3, 'same ABCDEF', from_hex('00112233445566778800'), NULL, 'different!', 'second slot'),
 (4, NULL, NULL, '', 'different!', 'second slot'),
 (5, 'same ABCDEF', from_hex('00112233445566778800'), '', 'different!', 'second slot')
) AS t(id, note, metadata, other, extra, slot_collision) ORDER BY id";
$expected = [
 [1, 'same ABCDEFG', hex2bin('00112233445566778899'), 'collision one', 'other text', 'first slot'],
 [2, 'same ABCDEFG', hex2bin('00112233445566778899'), 'collision two', 'different!', 'first slot'],
 [3, 'same ABCDEF', hex2bin('00112233445566778800'), null, 'different!', 'second slot'],
 [4, null, null, '', 'different!', 'second slot'],
 [5, 'same ABCDEF', hex2bin('00112233445566778800'), '', 'different!', 'second slot'],
];
foreach ([false, true] as $native) {
    $db->setAttribute(PDO::DUCKDB_ATTR_NATIVE_STRUCTURES, $native);
    $stmt = $db->prepare($sql);
    $stmt->execute();
    $first = $stmt->fetch(PDO::FETCH_NUM);
    $other = $db->query("SELECT 'interleaved result' FROM range(3)");
    check($other->fetchColumn() === 'interleaved result');
    $rest = $stmt->fetchAll(PDO::FETCH_NUM);
    check(array_merge([$first], $rest) === $expected);
    $stmt->closeCursor();
    $stmt->execute();
    check($stmt->fetchAll(PDO::FETCH_NUM) === $expected);
    $stmt->closeCursor();
}
echo "bounded reuse, binary equality, independent writes and cursor resets: ok\n";
?>
--EXPECT--
bounded reuse, binary equality, independent writes and cursor resets: ok
