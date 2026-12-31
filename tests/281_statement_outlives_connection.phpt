--TEST--
pdo_duckdb: a statement freed after its PDO object by the cycle collector or at request shutdown
--EXTENSIONS--
pdo
pdo_duckdb
--INI--
zend.enable_gc=1
--FILE--
<?php
// The cycle collector and request shutdown can free the PDO object, and its
// connection, before a statement that still belongs to it. The statement's
// result must be gone by then, and its destructor must not use the connection.
$dir = __DIR__ . '/281_work';
@mkdir($dir);
$path = $dir . '/gc.duckdb';

function connect(string $path): PDO
{
    return new PDO('duckdb:' . $path, null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
}

function make_cycle(string $path, bool $low_handle, string $state): void
{
    $holder = new stdClass;
    $holder->self = $holder;
    $placeholder = $low_handle ? new stdClass : null;
    $db = connect($path);
    if ($state === 'streaming') {
        $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, true);
    }
    // Frees the lower object handle so the statement reuses it.
    $placeholder = null;
    $first = $db->prepare("SELECT i, 'row ' || i AS s, [i] AS l FROM range(10000) r(i)");
    $second = $db->prepare('INSERT INTO t VALUES (?)');
    if ($state !== 'prepared') {
        $first->execute();
        $first->fetch();
    }
    if ($state === 'transaction') {
        $db->beginTransaction();
        $second->execute([1]);
    }
    $holder->db = $db;
    $holder->statements = [$first, $second];
}

connect($path)->exec('CREATE TABLE t (i INTEGER)');
foreach ([false, true] as $low) {
    foreach (['prepared', 'buffered', 'streaming', 'transaction'] as $state) {
        make_cycle($path, $low, $state);
        $collected = gc_collect_cycles();
        printf("low=%d %s collected=%s rows=%d\n", $low, $state, $collected > 0 ? 'yes' : 'no',
            connect($path)->query('SELECT count(*) FROM t')->fetchColumn());
    }
}

// Left for request shutdown, which frees objects from the newest handle down;
// a debug build of PHP collects the cycles first.
gc_disable();
foreach ([false, true] as $low) {
    foreach (['prepared', 'buffered', 'streaming'] as $state) {
        make_cycle($path, $low, $state);
    }
}
echo "done\n";
?>
--CLEAN--
<?php
$dir = __DIR__ . '/281_work';
foreach (glob($dir . '/*') ?: [] as $f) {
    @unlink($f);
}
@rmdir($dir);
?>
--EXPECT--
low=0 prepared collected=yes rows=0
low=0 buffered collected=yes rows=0
low=0 streaming collected=yes rows=0
low=0 transaction collected=yes rows=0
low=1 prepared collected=yes rows=0
low=1 buffered collected=yes rows=0
low=1 streaming collected=yes rows=0
low=1 transaction collected=yes rows=0
done
