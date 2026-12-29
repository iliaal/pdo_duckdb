--TEST--
pdo_duckdb: cached scalar, canonical nested and native decimal text share width and scale semantics
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
$cases = [
    '4,0' => ['0', '1', '-9999'],
    '4,4' => ['0', '-0.0001', '0.9999'],
    '5,2' => ['0', '-0.01', '999.99'],
    '9,0' => ['-999999999', '0', '999999999'],
    '10,5' => ['-99999.99999', '0', '3.14159'],
    '18,0' => ['-999999999999999999', '0', '999999999999999999'],
    '19,2' => ['-99999999999999999.99', '0', '0.01'],
    '38,0' => ['0','9223372036854775807','9223372036854775808',
        '18446744073709551615','18446744073709551616','18446744073709551617',
        '-18446744073709551615','-18446744073709551616','-18446744073709551617',
        '-99999999999999999999999999999999999999'],
    '38,38' => ['0','-0.00000000000000000000000000000000000001',
        '0.99999999999999999999999999999999999999'],
];
$count = 0;
foreach ($cases as $meta => $literals) {
    $type = "DECIMAL($meta)";
    $values = array_map(fn($v) => "('$v'::$type)", $literals);
    $values[] = "(NULL::$type)";
    $sql = "WITH vals(v) AS (VALUES " . implode(',', $values) . "),
        cells AS (SELECT v, [v, NULL, -v] l, [v, NULL, -v]::$type" . "[3] a,
                         {'amount': v} s, MAP(['amount'], [v]) m FROM vals)
        SELECT v, v::VARCHAR tv, (-v)::VARCHAR tn,
            l, l::VARCHAR tl, a, a::VARCHAR ta, s, s::VARCHAR ts, m, m::VARCHAR tm
        FROM cells";
    foreach ([false, true] as $native) {
        $stmt = $db->prepare($sql, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => $native]);
        $stmt->execute();
        $rows = $stmt->fetchAll(PDO::FETCH_ASSOC);
        if (count($rows) !== count($values)) throw new RuntimeException('missing rows');
        foreach ($rows as $row) {
            if ($row['v'] !== $row['tv']) throw new RuntimeException("scalar $meta");
            if ($native) {
                $expected = [$row['tv'], null, $row['tn']];
                if ($row['l']->value !== $expected || $row['a']->value !== $expected
                    || $row['s']->value !== ['amount' => $row['tv']]
                    || $row['m']->value !== [['key' => 'amount', 'value' => $row['tv']]]) {
                    throw new RuntimeException("native $meta");
                }
            } else {
                foreach (['l', 'a', 's', 'm'] as $k) {
                    if ($row[$k] !== $row['t'.$k]) throw new RuntimeException("canonical $meta $k");
                }
            }
            $count++;
        }
    }
}
echo "$count scalar/nested/native rows\n";

// Shared signed magnitude: carry across the low limb, extremes and zero.
$huge = ['-170141183460469231731687303715884105728',
    '-18446744073709551617', '-18446744073709551616', '-18446744073709551615',
    '-9223372036854775808', '-1', '0', '9223372036854775808',
    '18446744073709551615', '18446744073709551616', '18446744073709551617',
    '170141183460469231731687303715884105727'];
foreach ($huge as $value) {
    $expr = "'$value'::HUGEINT";
    $sql = "SELECT $expr AS v, [$expr,NULL] AS l, [$expr,NULL]::VARCHAR AS tl";
    foreach ([false, true] as $native) {
        $stmt = $db->prepare($sql, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => $native]);
        $stmt->execute();
        [$scalar, $list, $expected] = $stmt->fetch(PDO::FETCH_NUM);
        if ($scalar !== $value || ($native ? $list->value !== [$value, null] : $list !== $expected)) {
            throw new RuntimeException("signed magnitude $value");
        }
        $stmt->closeCursor();
    }
}
echo count($huge), " signed HUGEINTs\n";

// Different widths/scales in one row, nulls, multiple chunks and reexecution.
$sql = "WITH ledger AS (SELECT i,
    CASE WHEN i%17=0 THEN NULL ELSE ((i%199-99)*0.01)::DECIMAL(4,2) END AS tax,
    ((i*17)%199999-99999)::DECIMAL(9,2) AS price,
    ((i*7919)%1999999-999999)::DECIMAL(18,5) AS total,
    CASE WHEN i%2=0 THEN '18446744073709551616.1234'::DECIMAL(38,4) + i::DECIMAL(38,4)
         ELSE '-18446744073709551616.1234'::DECIMAL(38,4) - i::DECIMAL(38,4) END AS balance
    FROM range(4200) t(i)),
    cells AS (SELECT i, tax, price, total, balance,
        [tax, NULL] l, [price, -price]::DECIMAL(9,2)[2] a,
        {'amount': total} s, MAP(['balance'], [balance]) m FROM ledger)
    SELECT tax, tax::VARCHAR tt, price, price::VARCHAR tp,
        total, total::VARCHAR tu, balance, balance::VARCHAR tb,
        l, l::VARCHAR tl, a, a::VARCHAR ta, s, s::VARCHAR ts, m, m::VARCHAR tm
    FROM cells WHERE i >= ? ORDER BY i";
foreach ([false, true] as $streaming) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $streaming);
    $stmt = $db->prepare($sql);
    foreach ([0, 2047, 4097] as $start) {
        $stmt->execute([$start]);
        $rows = 0;
        while ($row = $stmt->fetch(PDO::FETCH_NUM)) {
            for ($i = 0; $i < count($row); $i += 2) {
                if ($row[$i] !== $row[$i+1]) throw new RuntimeException("chunk $start/$rows/$i");
            }
            $rows++;
        }
        if ($rows !== 4200 - $start) throw new RuntimeException('short result');
        $stmt->closeCursor();
    }
}
echo "mixed chunks and reexecution OK\n";
?>
--EXPECT--
86 scalar/nested/native rows
12 signed HUGEINTs
mixed chunks and reexecution OK
