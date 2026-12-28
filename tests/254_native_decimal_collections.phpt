--TEST--
pdo_duckdb: native decimal collections preserve scalar text across widths and scales
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');
$cases = 0;
foreach ([1, 4, 5, 9, 10, 18, 19, 38] as $width) {
    for ($scale = 0; $scale <= $width; $scale++) {
        $digits = str_repeat('9', $width);
        $maximum = $scale ? substr($digits, 0, $width - $scale) . '.' . substr($digits, -$scale) : $digits;
        $type = "DECIMAL($width,$scale)";
        $values = "[0::$type, '$maximum'::$type, '-$maximum'::$type, NULL, 0::$type]";
        $sql = "SELECT $values AS v";
        $expected = $db->query("SELECT unnest(v) FROM ($sql)")->fetchAll(PDO::FETCH_COLUMN);
        foreach ([$sql, "SELECT v::$type" . '[5] AS v FROM (' . $sql . ')'] as $query) {
            $stmt = $db->prepare($query, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
            $stmt->execute();
            $value = $stmt->fetchColumn();
            $stmt->closeCursor();
            if (!$value instanceof stdClass || $value->value !== $expected) {
                throw new Exception("decimal collection mismatch: $type");
            }
            $cases++;
        }
    }
}
echo "$cases width/scale collections OK\n";
$db->setAttribute(PDO::DUCKDB_ATTR_NATIVE_STRUCTURES, true);
foreach ([false, true] as $streaming) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $streaming);
    $stmt = $db->query("SELECT CASE WHEN i%17=0 THEN NULL ELSE
        CASE WHEN i%13=0 THEN []::DECIMAL(12,2)[] ELSE
        [i::DECIMAL(12,2), NULL, (-i)::DECIMAL(12,2)] END END
        FROM range(5000) t(i)");
    $i = 0;
    while ($row = $stmt->fetch(PDO::FETCH_NUM)) {
        $expected = $i%17 === 0 ? null : ($i%13 === 0 ? [] : ["$i.00", null, ($i ? "-$i.00" : '0.00')]);
        $actual = $row[0] === null ? null : $row[0]->value;
        if ($actual !== $expected) throw new Exception("chunk row $i");
        $i++;
    }
    if ($i !== 5000) throw new Exception('short result');
}
echo "NULL, empty, offsets, and streaming OK\n";
$value = $db->query("SELECT {'prices': [[1.25::DECIMAL(4,2), NULL], []::DECIMAL(4,2)[]]}")->fetchColumn();
if ($value->value !== ['prices' => [['1.25', null], []]]) throw new Exception('nested lists');
echo "nested lists OK\n";
$db->exec('CREATE TYPE decimal_alias AS DECIMAL(12,2)');
$value = $db->query('SELECT [1.25, NULL, -1.25]::decimal_alias[]')->fetchColumn();
if ($value->value !== ['1.25', null, '-1.25']) throw new Exception('decimal alias');
echo "decimal alias OK\n";
foreach ([127, 128] as $depth) {
    try {
        $value = $db->query('SELECT ' . str_repeat('[', $depth)
            . '1.25::DECIMAL(4,2)' . str_repeat(']', $depth))->fetchColumn()->value;
        if ($depth === 128) throw new Exception('expected depth error');
        for ($i = 0; $i < $depth; $i++) $value = $value[0];
        if ($value !== '1.25') throw new Exception('deepest decimal changed');
    } catch (PDOException $e) {
        if ($depth !== 128 || $e->getCode() !== 'HY000'
            || !str_contains($e->getMessage(), 'DuckDB value exceeds the maximum nesting depth (128)')) throw $e;
    }
}
echo "depth limit preserved\n";
?>
--EXPECT--
224 width/scale collections OK
NULL, empty, offsets, and streaming OK
nested lists OK
decimal alias OK
depth limit preserved
