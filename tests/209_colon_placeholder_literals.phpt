--TEST--
pdo_duckdb: query() and prepare() read a leading-colon slice or struct value as a placeholder; exec() does not
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);

// Each form fails only because the scan reads its colon as a placeholder:
// the error is an unbound value or a parser error, and exec(), which
// doesn't scan, runs the same SQL.
$unbound = 'Values were not provided';
$parser = 'Parser Error';
$fails = [
    "SELECT [1,2,3][:2]" => $unbound,
    "SELECT 'abcdef'[:3]" => $unbound,
    "SELECT x[:n] FROM (SELECT [1,2,3] x, 2 n)" => $unbound,
    'SELECT x["i":n] FROM (SELECT [1,2,3] x, 1 i, 2 n)' => $unbound,
    "SELECT [1,2,3][1 :2]" => $parser,
    "SELECT {'k':1}" => $parser,
    "SELECT {'k':_x} FROM (SELECT 1 _x)" => $parser,
];
foreach ($fails as $sql => $reason) {
    foreach (['query', 'prepare'] as $method) {
        try {
            $stmt = $db->$method($sql);
            $stmt->execute();
            throw new RuntimeException("$method accepted: $sql");
        } catch (PDOException $e) {
            if (!str_contains($e->getMessage(), $reason)) {
                throw new RuntimeException("$method $sql: " . $e->getMessage());
            }
        }
    }
    if ($db->exec($sql) === false) {
        throw new RuntimeException("exec rejected: $sql");
    }
}

$works = [
    "SELECT [1,2,3][1:2]" => '[1, 2]',
    "SELECT 'abcdef'[1:3]" => 'abc',
    "SELECT list_slice([1,2,3], 1, 2)" => '[1, 2]',
    "SELECT x[i:n] FROM (SELECT [1,2,3] x, 1 i, 2 n)" => '[1, 2]',
    "SELECT x[i_:n] FROM (SELECT [1,2,3] x, 1 i_, 2 n)" => '[1, 2]',
    "SELECT x[i2:n] FROM (SELECT [1,2,3] x, 1 i2, 2 n)" => '[1, 2]',
    "SELECT x[i\$:n] FROM (SELECT [1,2,3] x, 1 i\$, 2 n)" => '[1, 2]',
    "SELECT x[\u{e9}:n] FROM (SELECT [1,2,3] x, 1 \u{e9}, 2 n)" => '[1, 2]',
    "SELECT {'k': 1}" => "{'k': 1}",
];
foreach ($works as $sql => $expected) {
    $got = $db->query($sql)->fetchColumn();
    if ($got !== $expected) {
        throw new RuntimeException("$sql: " . var_export($got, true));
    }
}

$stmt = $db->prepare("SELECT [10,20,30][:n]");
$stmt->execute(['n' => 2]);
var_dump($stmt->fetchColumn());

// The CTAS row count differs across DuckDB versions; only acceptance matters.
var_dump($db->exec("CREATE TABLE t AS SELECT [1,2,3][:2] s, {'k':1} m") !== false);
var_dump($db->query("SELECT s, m FROM t")->fetch(PDO::FETCH_NUM));
?>
--EXPECT--
int(20)
bool(true)
array(2) {
  [0]=>
  string(6) "[1, 2]"
  [1]=>
  string(8) "{'k': 1}"
}
