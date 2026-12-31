--TEST--
pdo_duckdb: native string collections share recent byte-identical values without sharing writes
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:;threads=1', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
function check(bool $ok, string $message): void {
    if (!$ok) throw new RuntimeException($message);
}
$memoryChecks = PHP_INT_SIZE === 8 && !PHP_DEBUG && getenv('USE_ZEND_ALLOC') !== '0';
foreach (['VARCHAR', 'BLOB'] as $type) {
    foreach ([false, true] as $fixed) {
        foreach ([[32,7], [32,8], [32,64], [32,65], [7,64], [8,64]] as [$count,$length]) {
            $sizes = [];
            foreach (['alternate','mru','unique'] as $mode) {
                $expr = match ($mode) {
                    'alternate' => "CASE j%2 WHEN 0 THEN 1 ELSE 2 END",
                    'mru' => "CASE j%4 WHEN 1 THEN 2 WHEN 3 THEN 3 ELSE 1 END",
                    'unique' => 'j+10',
                };
                $value = $type === 'VARCHAR' ? "lpad(($expr)::VARCHAR, $length, 'x')" :
                    "from_hex(lpad(to_hex($expr), " . (2*$length) . ", '0'))";
                $list = "list_transform(range($count), lambda j: $value)";
                if ($fixed) $list = "($list)::$type" . "[$count]";
                $sql = "SELECT $list AS v FROM range(256)";
                $st = $db->query($sql);
                $start = memory_get_usage();
                $rows = $st->fetchAll(PDO::FETCH_COLUMN);
                $sizes[$mode] = memory_get_usage() - $start;
                $st->closeCursor();
                unset($st);
                check(count($rows) === 256, 'row count');
                $expected = [];
                for ($j=0; $j<$count; ++$j) {
                    $n = match($mode) { 'alternate' => $j%2 === 0 ? 1 : 2,
                        'mru' => $j%4 === 1 ? 2 : ($j%4 === 3 ? 3 : 1),
                        'unique' => $j+10 };
                    $expected[] = $type === 'VARCHAR' ? str_pad((string)$n, $length, 'x', STR_PAD_LEFT) :
                        hex2bin(str_pad(dechex($n), 2*$length, '0', STR_PAD_LEFT));
                }
                foreach ($rows as $row) check($row->value === $expected, 'nested value changed');
                unset($row);
                $rows[0]->value[0][0] = 'Z';
                if ($type === 'BLOB') check($rows[0]->value[0][0] === 'Z', 'binary write');
                check($rows[0]->value[2] === $expected[2] && $rows[1]->value === $expected, 'shared write escaped collection');
                unset($rows);
            }
            if ($memoryChecks) {
                $saved = $sizes['unique'] - $sizes['alternate'];
                if ($count >= 8 && $length >= 8 && $length <= 64) {
                    check($saved >= 256*($count-2)*16, "$type $count x $length did not reuse two values: $saved");
                    check($sizes['unique']-$sizes['mru'] >= $saved*0.30, 'older hit was not promoted');
                } else {
                    check(abs($saved) < 256*$count*8, "$type $count x $length outside bounded reuse: $saved");
                }
            }
        }
    }
}
echo "bounded reuse, MRU, independent writes OK\n";

foreach ([false,true] as $streaming) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $streaming);
    foreach ([false,true] as $fixed) {
        $values = ['Status ABCD','Status ABC','Status ABCD','Status EFGH','Status ABC',
            'Status EFG','Status ABCD',null,'Status EFG','Status EFGH','Status EFGH',''];
        $text = '[' . implode(',',array_map(fn($v)=>$v===null?'NULL':"'$v'",$values)) . ']';
        $blob = '[' . implode(',',array_map(fn($v)=>$v===null?'NULL':"from_hex('".bin2hex($v)."')",$values)) . ']';
        $sql = "SELECT " . ($fixed ? "$text::VARCHAR[12],$blob::BLOB[12]" : "$text,$blob") . " FROM range(4099)";
        $stmt = $db->query($sql);
        $retained = $stmt->fetch(PDO::FETCH_NUM);
        for ($i=1; $i<4099; ++$i) {
            $row = $stmt->fetch(PDO::FETCH_NUM);
            check($row[0]->value === $values && $row[1]->value === $values, "row $i");
        }
        check($stmt->fetch() === false, 'extra row');
        $stmt->closeCursor();
        $stmt->execute();
        $next = $stmt->fetch(PDO::FETCH_NUM);
        $stmt->closeCursor();
        $next[0]->value[0][0] = 'Z';
        check($retained[0]->value === $values && $retained[1]->value === $values, 'cursor or mutation changed retained row');
    }
}
echo "length, bytes, NULL, empty and cursor lifetime OK\n";
$value = $db->query("SELECT {items: [['READY-FOR-DISPATCH', 'OUT-FOR-DELIVERY', 'READY-FOR-DISPATCH', NULL, 'READY-FOR-DISPATCH', 'OUT-FOR-DELIVERY', 'READY-FOR-DISPATCH', 'OUT-FOR-DELIVERY'], []::VARCHAR[]]}")->fetchColumn();
check($value->value['items'][1] === [] && $value->value['items'][0][2] === 'READY-FOR-DISPATCH', 'nested collection');
echo "nested collections OK\n";
?>
--EXPECT--
bounded reuse, MRU, independent writes OK
length, bytes, NULL, empty and cursor lifetime OK
nested collections OK
