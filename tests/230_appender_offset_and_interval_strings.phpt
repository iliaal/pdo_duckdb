--TEST--
pdo_duckdb: Appender stores the instant of a TIMESTAMPTZ string with an offset or zone, and casts INTERVAL strings
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
// DuckDB's own string append drops a TIMESTAMPTZ offset and has no INTERVAL
// cast. The query log shows which strings still run the CAST probe.
$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:') : new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$db->exec("SET TimeZone='America/Toronto'");
$db->exec("CALL enable_logging('QueryLog')");
$probes = fn () => (int) $db->query("SELECT count(*) FROM duckdb_logs WHERE type = 'QueryLog'"
    . " AND message LIKE 'SELECT CAST(? AS %'")->fetchColumn();
$cases = [
    'TIMESTAMPTZ' => ['2026-07-01T10:00:00+05:30', '2026-07-01 10:00:00.25-08', '2026-07-01T10:00:00Z',
        '2026-07-01 10:00:00', '2026-07-01 10:00:00 Europe/Paris', 'infinity',
        '2026-07-01 10:00:00 Nope/Zone', '2026-13-01 10:00:00+05:30', '', "\xff"],
    'INTERVAL' => ['1 day', '-1 month 2 days 03:04:05', '90 minutes', '1 fortnight', ''],
];
foreach ($cases as $type => $values) {
    $db->exec("CREATE TABLE t_$type (id INTEGER, v $type)");
    $app = $db->duckdbAppender("t_$type");
    foreach ($values as $id => $value) {
        $before = $probes();
        try {
            $app->appendRow($id, $value);
            $result = 'appended';
        } catch (PDOException $e) {
            $result = 'rejected';
        }
        printf("%s '%s': %s, probes %d\n", $type, addcslashes($value, "\xff"), $result, $probes() - $before);
    }
    // The rejected strings left the appender and its buffered rows alone.
    $app->appendRow(99, null);
    $app->close();
    foreach ($db->query("SELECT id, v FROM t_$type ORDER BY id", PDO::FETCH_NUM) as [$id, $v]) {
        echo "  $id=", $v ?? 'NULL', "\n";
    }
}

// One row holds two cast strings and a nested value.
$db->exec('CREATE TABLE m (a TIMESTAMPTZ, b INTERVAL, c TIMESTAMPTZ[])');
$app = $db->duckdbAppender('m');
$app->appendRow('2026-07-01 10:00:00+02', '2 days', ['2026-07-01 10:00:00-02']);
$app->close();
echo implode(' | ', $db->query('SELECT * FROM m')->fetch(PDO::FETCH_NUM)), "\n";
?>
--EXPECT--
TIMESTAMPTZ '2026-07-01T10:00:00+05:30': appended, probes 0
TIMESTAMPTZ '2026-07-01 10:00:00.25-08': appended, probes 0
TIMESTAMPTZ '2026-07-01T10:00:00Z': appended, probes 0
TIMESTAMPTZ '2026-07-01 10:00:00': appended, probes 0
TIMESTAMPTZ '2026-07-01 10:00:00 Europe/Paris': appended, probes 1
TIMESTAMPTZ 'infinity': appended, probes 0
TIMESTAMPTZ '2026-07-01 10:00:00 Nope/Zone': rejected, probes 1
TIMESTAMPTZ '2026-13-01 10:00:00+05:30': rejected, probes 1
TIMESTAMPTZ '': rejected, probes 1
TIMESTAMPTZ '\377': rejected, probes 0
  0=2026-07-01 04:30:00+00
  1=2026-07-01 18:00:00.25+00
  2=2026-07-01 10:00:00+00
  3=2026-07-01 10:00:00+00
  4=2026-07-01 08:00:00+00
  5=infinity
  99=NULL
INTERVAL '1 day': appended, probes 0
INTERVAL '-1 month 2 days 03:04:05': appended, probes 0
INTERVAL '90 minutes': appended, probes 0
INTERVAL '1 fortnight': rejected, probes 1
INTERVAL '': rejected, probes 1
  0=1 day
  1=-1 month 2 days 03:04:05
  2=01:30:00
  99=NULL
2026-07-01 08:00:00+00 | 2 days | ['2026-07-01 12:00:00+00']
