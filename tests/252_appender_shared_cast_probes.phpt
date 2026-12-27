--TEST--
pdo_duckdb: Appender prepares one cast per exact scalar type and rebinds shared probes
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:;threads=1') : new PDO('duckdb::memory:;threads=1');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$db->exec("CREATE TYPE money AS DECIMAL(4,1)");
$db->exec("CREATE TABLE t (a INTEGER, b DECIMAL(4,1), c INTEGER, d DECIMAL(4,2),
    e DECIMAL(5,1), f money, g TIMESTAMPTZ, h TIMESTAMPTZ, v VARCHAR, l INTEGER[])");
$db->exec("CALL enable_logging('QueryLog')");
$counts = fn() => $db->query("SELECT message, count(*) FROM duckdb_logs WHERE type = 'QueryLog'
    AND message LIKE 'SELECT CAST(? AS %' GROUP BY message ORDER BY message")->fetchAll(PDO::FETCH_NUM);
$a = $db->duckdbAppender('t');
// DuckDB 2 logs prepare as well as execute; 1.5 logs only execution.
if (str_starts_with($db->query('SELECT version()')->fetchColumn(), 'v2.')) {
    $actual = $counts();
    $expected = [
        ['SELECT CAST(? AS DECIMAL(4,1))', 1],
        ['SELECT CAST(? AS DECIMAL(4,2))', 1],
        ['SELECT CAST(? AS DECIMAL(5,1))', 1],
        ['SELECT CAST(? AS INTEGER)', 1],
        ['SELECT CAST(? AS TIMESTAMPTZ)', 1],
    ];
    if ($actual !== $expected) echo json_encode($actual), "\n";
}
echo "cast probe setup OK\n";

// Timestamp probes must bind and resolve different named-zone values, even
// when two target columns use the same prepared statement.
$good = ['1', '12.3', '2', '99.99', '1234.5', '99.9',
    '2025-01-01 08:00:00 America/New_York', '2025-07-01 08:00:00 America/New_York',
    'not a number', [1, 2]];
$a->appendRow(...$good);
foreach ([0 => 'oops', 2 => 'oops', 1 => '1000.0', 3 => '100.00', 4 => '10000.0',
          5 => '1000.0', 6 => 'not a time', 7 => 'not a time'] as $idx => $bad) {
    $row = $good;
    $row[$idx] = $bad;
    try {
        $a->appendRow(...$row);
        echo "accepted $idx\n";
    } catch (PDOException $e) {
        echo "rejected $idx\n";
    }
}
$row = $good;
$row[0] = '3'; $row[2] = '4'; $row[1] = '8.5'; $row[3] = '3.25'; $row[4] = '8765.4'; $row[5] = '5.4';
$a->appendRow(...$row);
$a->close();

// A separate appender (with selected, reordered columns) owns its own
// probes, even if the original is released while the new one is live.
$b = $db->duckdbAppender('t', null, ['c', 'a', 'd', 'b']);
unset($a);
$b->appendRow('6', '5', '2.25', '9.8');
$b->close();
unset($b);
foreach ($db->query("SELECT a, b::VARCHAR, c, d::VARCHAR, e::VARCHAR, f::VARCHAR,
    epoch(g), epoch(h), v, l::VARCHAR FROM t ORDER BY a")->fetchAll(PDO::FETCH_NUM) as $r) {
    echo json_encode($r), "\n";
}
?>
--EXPECT--
cast probe setup OK
rejected 0
rejected 2
rejected 1
rejected 3
rejected 4
rejected 5
rejected 6
rejected 7
[1,"12.3",2,"99.99","1234.5","99.9",1735736400,1751371200,"not a number","[1, 2]"]
[3,"8.5",4,"3.25","8765.4","5.4",1735736400,1751371200,"not a number","[1, 2]"]
[5,"9.8",6,"2.25",null,null,null,null,null,null]
