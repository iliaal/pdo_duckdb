--TEST--
PDO DuckDB reuses two alternating scalar strings without changing values or cursor lifetimes
--EXTENSIONS--
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
function check(bool $ok, string $message): void {
    if (!$ok) throw new RuntimeException($message);
}
foreach ([8, 64] as $length) {
    $sizes = [];
    foreach (['alternate', 'mru', 'unique'] as $mode) {
        $text = match ($mode) {
            'alternate' => "rpad(CASE i % 2 WHEN 0 THEN 'A' ELSE 'B' END, $length, 'x')",
            'mru' => "rpad(CASE i % 4 WHEN 1 THEN 'B' WHEN 3 THEN 'C' ELSE 'A' END, $length, 'x')",
            'unique' => "lpad(i::VARCHAR, $length, '0')",
        };
        $hex = match ($mode) {
            'alternate' => "repeat(CASE i % 2 WHEN 0 THEN '00' ELSE '01' END, $length)",
            'mru' => "repeat(CASE i % 4 WHEN 1 THEN '01' WHEN 3 THEN '02' ELSE '00' END, $length)",
            'unique' => "lpad(to_hex(i), " . (2 * $length) . ", '0')",
        };
        $stmt = $db->query("SELECT $text, from_hex($hex) FROM range(4096) t(i)");
        $before = memory_get_usage();
        $rows = $stmt->fetchAll(PDO::FETCH_NUM);
        $sizes[$mode] = memory_get_usage() - $before;
        check(count($rows) === 4096, 'missing rows');
        if ($mode !== 'unique') {
            $a = ['A' . str_repeat('x', $length - 1), str_repeat("\0", $length)];
            $b = ['B' . str_repeat('x', $length - 1), str_repeat("\x01", $length)];
            $c = ['C' . str_repeat('x', $length - 1), str_repeat("\x02", $length)];
            foreach ($rows as $i => $row) {
                $expected = $i % 2 === 0 ? $a : ($mode === 'mru' && $i % 4 === 3 ? $c : $b);
                check($row === $expected, 'alternating value changed');
            }
            unset($row);
            // The third row hits the older entry after two distinct inserts.
            $rows[2][0][0] = 'Z';
            $rows[2][1][0] = "\xff";
            check($rows[0] === $a && $rows[4] === $a && $rows[1] === $b, 'shared write escaped');
        }
        unset($rows, $stmt);
    }
    if (memory_get_usage() !== 0) {
        check($sizes['unique'] - $sizes['alternate'] >= 4096 * 2 * 16, "$length-byte alternating values did not share storage");
        // A hit on the older A must promote it so the next B/C miss evicts
        // the other value instead; every other row can reuse A.
        check($sizes['unique'] - $sizes['mru'] >= 0.40 * ($sizes['unique'] - $sizes['alternate']), "$length-byte recurring A was not retained");
    }
}

// Lookup must compare both slots by length and bytes, without assuming the
// older slot matches just because the newer one missed. The shorter string
// is a prefix of the older one, so removing the length guard gives a safe
// but wrong result. A third distinct value also forces an eviction.
foreach ([
    ['Status ABCD', 'Status EFGH', 'Status IJKL', 'Status ABCD'],
    ['Status ABCD', 'Status EFGH', 'Status ABC', 'Status ABCD'],
] as $values) {
    $rows = [];
    foreach ($values as $id => $value) {
        $rows[] = "($id, '$value', from_hex('" . bin2hex($value) . "'))";
    }
    $sql = 'SELECT note, code FROM (VALUES ' . implode(',', $rows) . ') AS t(id,note,code) ORDER BY id';
    $expected = array_map(static fn($v) => [$v, $v], $values);
    foreach ([false, true] as $native) {
        $db->setAttribute(PDO::DUCKDB_ATTR_NATIVE_STRUCTURES, $native);
        $stmt = $db->prepare($sql);
        $stmt->execute();
        $first = $stmt->fetch(PDO::FETCH_NUM);
        $other = $db->query("SELECT 'different status' FROM range(2)");
        check($other->fetchColumn() === 'different status', 'interleaved cursor changed');
        check(array_merge([$first], $stmt->fetchAll(PDO::FETCH_NUM)) === $expected, 'older slot comparison or eviction changed output');
        $stmt->closeCursor();
        $stmt->execute();
        check($stmt->fetchAll(PDO::FETCH_NUM) === $expected, 're-executed result changed');
        $stmt->closeCursor();
    }
}
echo "OK\n";
?>
--EXPECT--
OK
