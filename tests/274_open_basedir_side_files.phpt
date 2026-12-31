--TEST--
pdo_duckdb: open_basedir also covers the write-ahead log files next to a database
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows' || !function_exists('symlink')) die('skip symbolic links unavailable');
?>
--FILE--
<?php
$root = __DIR__ . '/274_side_files';
mkdir($root);
mkdir("$root/in");
mkdir("$root/out");
$options = [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION];
foreach (['open', 'log', 'recovery', 'inside'] as $name) {
    $db = new PDO("duckdb:$root/in/$name.db", null, null, $options);
    $db->exec('CREATE TABLE t (i INTEGER)');
    $db = null;
    file_put_contents("$root/out/$name", 'outside');
}
symlink("$root/out/open", "$root/in/open.db.wal.recovery");
symlink("$root/out/log", "$root/in/log.db.wal");
symlink("$root/out/recovery", "$root/in/recovery.db.wal.recovery");
symlink("$root/in/log.db", "$root/in/alias.db");

function attempt(string $label, callable $use): void
{
    try {
        echo "$label: " . $use() . "\n";
    } catch (PDOException $e) {
        echo "$label: ", preg_match('/open_basedir prohibits one|resolves outside open_basedir/', $e->getMessage())
            ? 'refused' : $e->getMessage(), "\n";
    }
}

$open = new PDO("duckdb:$root/in/open.db", null, null, $options);
ini_set('open_basedir', "$root/in");

attempt('already open', fn() => $open->query("SELECT content FROM read_text('$root/out/open')")->fetchColumn());
foreach (['log', 'alias', 'recovery', 'inside'] as $name) {
    attempt($name, function () use ($root, $name, $options) {
        $db = new PDO("duckdb:$root/in/$name.db", null, null, $options);
        $db->exec('INSERT INTO t VALUES (1)');
        return 'rows=' . $db->query('SELECT count(*) FROM t')->fetchColumn();
    });
}
?>
--CLEAN--
<?php
$root = __DIR__ . '/274_side_files';
foreach (['in', 'out'] as $dir) {
    foreach (glob("$root/$dir/*") as $file) {
        unlink($file);
    }
    rmdir("$root/$dir");
}
rmdir($root);
?>
--EXPECT--
already open: refused
log: refused
alias: refused
recovery: refused
inside: rows=1
