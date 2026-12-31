--TEST--
pdo_duckdb: a failed COMMIT leaves PDO outside the transaction DuckDB ended
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$path = __DIR__ . '/277_failed_commit.db';
@unlink($path);
$connect = fn() => new PDO("duckdb:$path", null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
$first = $connect();
$first->exec('CREATE TABLE t (id INTEGER PRIMARY KEY)');
$second = $connect();

$commits = [
    'commit()' => fn(PDO $db) => $db->commit(),
    'exec()' => fn(PDO $db) => $db->exec('COMMIT'),
    'batch' => fn(PDO $db) => $db->exec('SELECT 1; COMMIT'),
    'statement' => fn(PDO $db) => $db->prepare('COMMIT')->execute(),
];
$id = 0;
foreach ($commits as $name => $commit) {
    $id++;
    $first->beginTransaction();
    $second->beginTransaction();
    $first->exec("INSERT INTO t VALUES ($id)");
    $second->exec("INSERT INTO t VALUES ($id)");
    $first->commit();
    try {
        $commit($second);
        echo "$name: accepted\n";
        continue;
    } catch (PDOException $e) {
        echo "$name: ", str_contains($e->getMessage(), 'Failed to commit') ? 'failed' : $e->getMessage();
    }
    echo ', inTransaction=', var_export($second->inTransaction(), true);
    $second->beginTransaction();
    echo ', begin again=', var_export($second->inTransaction(), true);
    $second->rollBack();
    echo "\n";
}

// A statement that fails without ending the transaction leaves it open.
$second->beginTransaction();
foreach (['BEGIN TRANSACTION', 'SELECT * FROM missing'] as $sql) {
    try {
        $second->exec($sql);
    } catch (PDOException $e) {
    }
    var_dump($second->inTransaction());
}
$second->rollBack();
var_dump($second->inTransaction());
?>
--CLEAN--
<?php
@unlink(__DIR__ . '/277_failed_commit.db');
@unlink(__DIR__ . '/277_failed_commit.db.wal');
?>
--EXPECT--
commit(): failed, inTransaction=false, begin again=true
exec(): failed, inTransaction=false, begin again=true
batch: failed, inTransaction=false, begin again=true
statement: failed, inTransaction=false, begin again=true
bool(true)
bool(true)
bool(false)
