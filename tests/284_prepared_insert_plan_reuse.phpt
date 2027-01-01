--TEST--
pdo_duckdb: a prepared INSERT ... VALUES runs on the plan that prepare() made
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
$file = __DIR__ . '/284_prepared_insert_plan_reuse.json';
$db->exec("CREATE TYPE mood AS ENUM ('sad', 'ok')");

$run = function (string $columns, string $sql, array $rows, ?string $profile = null) use ($db) {
    $db->exec("CREATE OR REPLACE TABLE t ($columns)");
    $insert = $db->prepare($sql);
    $planned = 0;
    foreach ($rows as $row) {
        foreach ($row as $i => $value) {
            $type = [
                'integer' => PDO::PARAM_INT, 'boolean' => PDO::PARAM_BOOL, 'NULL' => PDO::PARAM_NULL,
            ][gettype($value)] ?? PDO::PARAM_STR;
            $insert->bindValue(is_int($i) ? $i + 1 : $i, $value, $type);
        }
        if ($profile !== null) {
            file_put_contents($profile, '');
        }
        $insert->execute();
        $insert->closeCursor();
        if ($profile !== null) {
            $planned += file_get_contents($profile) === '';
        }
    }
    $stored = $db->query('SELECT t::VARCHAR AS r FROM t ORDER BY r')->fetchAll(PDO::FETCH_COLUMN);
    echo $sql, $profile !== null ? "\n    planned again: $planned of " . count($rows) : '',
        "\n    ", implode("\n    ", $stored), "\n";
};

// A new plan for one row of bound values only inserts constants, and DuckDB writes no profile for that.
// It writes one for the plan of prepare(), which reads parameters.
$db->exec("SET enable_profiling = 'json'");
$db->exec('SET profiling_output = ' . $db->quote($file));
$run('a INTEGER', 'INSERT INTO t VALUES (?)', [[1], ['2'], [null], [true]], $file);
$run('a BIGINT, b VARCHAR', 'INSERT INTO t VALUES (?, ?)', [[1, 'x']], $file);
$run('a DOUBLE, b DECIMAL(9, 2), c DATE, d mood', 'INSERT INTO t VALUES (?, ?, ?, ?)',
    [['1.5', '2.345', '2024-02-29', 'ok'], [7, 8, null, null]], $file);
$run('a INTEGER, b DATE', 'INSERT INTO t VALUES (:a, :b)', [[':a' => '1', ':b' => '2024-01-01']], $file);
$run('a VARCHAR, b INTEGER', 'INSERT INTO t VALUES (:v, :v)', [[':v' => '05']], $file);
$db->exec('PRAGMA disable_profiling');

echo "-- other lists\n";
$run('a INTEGER, b VARCHAR', "INSERT INTO t (b, a) VALUES (?, ?), ('y', DEFAULT), (?, 5)", [[1, '2', 'z']]);
$run('a INTEGER', 'INSERT INTO t VALUES (?) RETURNING a + 1', [['1']]);

echo "-- parameters with another use\n";
$run('a BIGINT', 'INSERT INTO t VALUES (coalesce(?, 1) + 1)', [[2147483647]]);
$run('a BIGINT', 'INSERT INTO t VALUES ((SELECT coalesce(?, 1) + 1))', [[2147483647]]);
$run('a BIGINT', 'INSERT INTO t SELECT coalesce(?, 1) + 1', [[2147483647]]);
$run('a INTEGER PRIMARY KEY, b VARCHAR',
    "INSERT INTO t VALUES (:v, 'x'), (6, 'x') ON CONFLICT (a) DO UPDATE SET b = :v", [[':v' => '05'], [':v' => '05']]);
?>
--CLEAN--
<?php
@unlink(__DIR__ . '/284_prepared_insert_plan_reuse.json');
?>
--EXPECT--
INSERT INTO t VALUES (?)
    planned again: 0 of 4
    {'a': 1}
    {'a': 1}
    {'a': 2}
    {'a': NULL}
INSERT INTO t VALUES (?, ?)
    planned again: 0 of 1
    {'a': 1, 'b': x}
INSERT INTO t VALUES (?, ?, ?, ?)
    planned again: 0 of 2
    {'a': 1.5, 'b': 2.35, 'c': 2024-02-29, 'd': ok}
    {'a': 7.0, 'b': 8.00, 'c': NULL, 'd': NULL}
INSERT INTO t VALUES (:a, :b)
    planned again: 0 of 1
    {'a': 1, 'b': 2024-01-01}
INSERT INTO t VALUES (:v, :v)
    planned again: 1 of 1
    {'a': 05, 'b': 5}
-- other lists
INSERT INTO t (b, a) VALUES (?, ?), ('y', DEFAULT), (?, 5)
    {'a': 2, 'b': 1}
    {'a': 5, 'b': z}
    {'a': NULL, 'b': y}
INSERT INTO t VALUES (?) RETURNING a + 1
    {'a': 1}
-- parameters with another use
INSERT INTO t VALUES (coalesce(?, 1) + 1)
    {'a': 2147483648}
INSERT INTO t VALUES ((SELECT coalesce(?, 1) + 1))
    {'a': 2147483648}
INSERT INTO t SELECT coalesce(?, 1) + 1
    {'a': 2147483648}
INSERT INTO t VALUES (:v, 'x'), (6, 'x') ON CONFLICT (a) DO UPDATE SET b = :v
    {'a': 5, 'b': 05}
    {'a': 6, 'b': 05}
