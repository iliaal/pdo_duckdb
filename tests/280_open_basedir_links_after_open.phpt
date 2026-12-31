--TEST--
pdo_duckdb: open_basedir holds for links planted after a database is open
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows' || !function_exists('symlink') || !function_exists('shell_exec')) {
    die('skip symbolic links and a shell are required');
}
?>
--FILE--
<?php
$root = __DIR__ . '/280_links_after_open';
mkdir($root);
mkdir("$root/out");
mkdir("$root/in");
symlink("$root/in", "$root/basedir");
$options = [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION];
foreach (['existing', 'missing', 'tightened', 'swapped', 'inside'] as $name) {
    mkdir("$root/in/$name");
    $db = new PDO("duckdb:$root/in/$name/x.db", null, null, $options);
    $db->exec('CREATE TABLE t (i INTEGER)');
    $db = null;
}
foreach (['existing', 'x.db', 'x.db.wal', 'x.db.wal.checkpoint'] as $file) {
    file_put_contents("$root/out/$file", 'outside');
}

function attempt(string $label, PDO $db, string $sql): void
{
    try {
        $db->exec($sql);
        echo "$label: done\n";
    } catch (PDOException $e) {
        echo "$label: ", preg_match('/open_basedir prohibits|file system operations are disabled/', $e->getMessage())
            ? 'refused' : $e->getMessage(), "\n";
    }
}

$tightened = new PDO("duckdb:$root/in/tightened/x.db", null, null, $options);
ini_set('open_basedir', "$root/basedir");

foreach (['existing', 'missing', 'tightened'] as $name) {
    $db = $name === 'tightened' ? $tightened : new PDO("duckdb:$root/in/$name/x.db", null, null, $options);
    $db->query('SELECT 1')->fetchAll();
    $target = $name === 'existing' ? 'existing' : 'missing';
    /* PHP's own symlink() would refuse this target. */
    shell_exec("ln -s '$root/out/$target' '$root/in/$name/x.db.wal'");
    attempt("$name write", $db, 'INSERT INTO t VALUES (1)');
}
$db = $tightened = null;

$db = new PDO("duckdb:$root/in/swapped/x.db", null, null, $options);
$db->exec('INSERT INTO t VALUES (1)');
shell_exec("mv '$root/in/swapped' '$root/in/moved'; ln -s '$root/out' '$root/in/swapped'");
attempt('swapped directory checkpoint', $db, 'CHECKPOINT');
$db = null;
echo shell_exec("cd '$root/out' && for f in *; do echo \"\$f: \$(cat \$f)\"; done");

foreach (['INSERT INTO t VALUES (1)', 'CHECKPOINT', 'INSERT INTO t VALUES (2)'] as $sql) {
    $db = new PDO("duckdb:$root/basedir/inside/x.db", null, null, $options);
    attempt('inside', $db, $sql);
}
$db = null;
$db = new PDO("duckdb:$root/in/inside/x.db", null, null, $options);
echo 'rows=', $db->query('SELECT count(*) FROM t')->fetchColumn(), "\n";
?>
--CLEAN--
<?php
$root = __DIR__ . '/280_links_after_open';
foreach (['in/swapped', 'basedir'] as $link) {
    if (is_link("$root/$link")) {
        unlink("$root/$link");
    }
}
foreach ([...glob("$root/in/*"), "$root/in", "$root/out"] as $dir) {
    foreach (glob("$dir/{*,.[!.]*}", GLOB_BRACE) as $file) {
        unlink($file);
    }
    foreach (['', '.checkpoint', '.recovery'] as $suffix) {
        if (is_link("$dir/x.db.wal$suffix")) {
            unlink("$dir/x.db.wal$suffix");
        }
    }
    rmdir($dir);
}
rmdir($root);
?>
--EXPECT--
existing write: refused
missing write: refused
tightened write: refused
swapped directory checkpoint: refused
existing: outside
x.db: outside
x.db.wal: outside
x.db.wal.checkpoint: outside
inside: done
inside: done
inside: done
rows=2
