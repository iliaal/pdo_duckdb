--TEST--
pdo_duckdb: Appender runs no CAST probe for a plain number or an exponent string, and one for a bad string
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
// The query log records each run of the CAST probe. A plain DECIMAL, DOUBLE or
// FLOAT number and a valid exponent string must append without one, and an
// uncastable string takes exactly one. If the probe ran for every string, the
// accepted rows would log a probe too and the counts below would change.
$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:') : new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$db->exec("CALL enable_logging('QueryLog')");
$probes = fn () => (int) $db->query("SELECT count(*) FROM duckdb_logs WHERE type = 'QueryLog'"
    . " AND message LIKE 'SELECT CAST(? AS %'")->fetchColumn();
$cases = [
    ['DECIMAL(4,1)', '12.5', '1e2'],
    ['DOUBLE', '-0.5', '1e300'],
    ['FLOAT', '1.5', '1e3'],
];
foreach ($cases as $n => [$type, $plain, $exponent]) {
    $db->exec("CREATE TABLE t$n (v $type)");
    $app = $db->duckdbAppender("t$n");
    $start = $probes();
    $app->appendRow($plain);
    $afterPlain = $probes();
    $app->appendRow($exponent);
    $afterExponent = $probes();
    try {
        $app->appendRow('1e');
        echo "accepted '1e'\n";
    } catch (PDOException $e) {
    }
    $afterBad = $probes();
    $app->close();
    $rows = $db->query("SELECT v::VARCHAR FROM t$n ORDER BY rowid")->fetchAll(PDO::FETCH_COLUMN);
    printf("%s: '%s' probes %d, '%s' probes %d, '1e' probes %d, stored %s\n", $type, $plain, $afterPlain - $start,
        $exponent, $afterExponent - $afterPlain, $afterBad - $afterExponent, implode(' ', $rows));
}
?>
--EXPECT--
DECIMAL(4,1): '12.5' probes 0, '1e2' probes 0, '1e' probes 1, stored 12.5 100.0
DOUBLE: '-0.5' probes 0, '1e300' probes 0, '1e' probes 1, stored -0.5 1e+300
FLOAT: '1.5' probes 0, '1e3' probes 0, '1e' probes 1, stored 1.5 1000.0
