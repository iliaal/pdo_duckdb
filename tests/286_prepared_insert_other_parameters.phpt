--TEST--
pdo_duckdb: a prepared INSERT whose parameters are also used outside its VALUES list keeps their bound types
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
$run = function (string $columns, string $sql, array $values) use ($db) {
    $db->exec("CREATE OR REPLACE TABLE t ($columns)");
    if (str_contains($sql, 'CONFLICT')) {
        $db->exec('INSERT INTO t VALUES (1, 0)');
    }
    try {
        $insert = $db->prepare($sql);
        foreach ($values as $i => $value) {
            $insert->bindValue($i + 1, $value, is_int($value) ? PDO::PARAM_INT : PDO::PARAM_STR);
        }
        $insert->execute();
        $stored = json_encode($db->query('SELECT COLUMNS(*)::VARCHAR FROM t ORDER BY ALL')->fetchAll(PDO::FETCH_NUM));
    } catch (PDOException $e) {
        $stored = preg_replace('/^SQLSTATE\[\w+\]: [^:]+: \d+ /', '', strtok($e->getMessage(), "\n"));
    }
    echo $sql, "\n    ", $stored, "\n";
};

// The BIGINT bound to LIMIT, OFFSET and ORDER BY stays a BIGINT, as if the INSERT had no VALUES list.
$run('a INTEGER', 'INSERT INTO t VALUES (?), (?) LIMIT coalesce(?, 1) + 1', [1, 2, 2147483647]);
$run('a INTEGER', 'INSERT INTO t VALUES (?), (?) OFFSET coalesce(?, 0) + 1', [1, 2, 2147483647]);
$run('a INTEGER', 'INSERT INTO t VALUES (?), (?) LIMIT ? + 1', [1, 2, 2147483647]);
$run('a VARCHAR', 'INSERT INTO t VALUES (?), (?) ORDER BY (#1 > ?) DESC, #1 LIMIT 1', [10, 2, 5]);
$run('a VARCHAR', 'INSERT INTO t VALUES (?), (?) ORDER BY #1 DESC LIMIT ?', [10, 2, 1]);

// Parameters in a WITH clause, a WHERE clause, a subquery, a UNION or ON CONFLICT.
$run('a INTEGER', 'WITH c AS (SELECT ? + 1 x) INSERT INTO t VALUES (?)', [2147483647, 6]);
$run('a INTEGER', 'INSERT INTO t WITH c AS (SELECT ? + 1 x) SELECT * FROM (VALUES (?))', [2147483647, 6]);
$run('a INTEGER', 'INSERT INTO t SELECT * FROM (VALUES (?), (?)) WHERE #1 + ? > 0', [1, 2, 2147483647]);
$run('a INTEGER', 'INSERT INTO t VALUES ((SELECT ? + 1)), (?)', [2147483646, 6]);
$run('a INTEGER', 'INSERT INTO t VALUES (?) UNION ALL SELECT ? + 1', [1, 2147483647]);
$run('a INTEGER PRIMARY KEY, b INTEGER',
    'INSERT INTO t VALUES (?, ?) ON CONFLICT DO UPDATE SET b = excluded.b + ?', [1, 5, 2147483647]);
$run('a INTEGER PRIMARY KEY, b INTEGER',
    'INSERT INTO t VALUES (?, ?) ON CONFLICT DO UPDATE SET b = excluded.b WHERE ? + 1 > 0', [1, 5, 2147483647]);
$run('a INTEGER PRIMARY KEY, b VARCHAR',
    'INSERT INTO t VALUES (?, ?) ON CONFLICT DO UPDATE SET b = excluded.b WHERE excluded.b > ?', [1, 10, 5]);

// A plain VALUES list still converts its values to the column types.
$run('a INTEGER PRIMARY KEY, b VARCHAR', 'INSERT INTO t VALUES (?, ?) ON CONFLICT DO NOTHING', [2, 5]);
$run('a VARCHAR, b INTEGER', 'INSERT INTO t VALUES (?, ?), (?, ?)', [1, '05', 2, '06']);
?>
--EXPECT--
INSERT INTO t VALUES (?), (?) LIMIT coalesce(?, 1) + 1
    [["1"],["2"]]
INSERT INTO t VALUES (?), (?) OFFSET coalesce(?, 0) + 1
    []
INSERT INTO t VALUES (?), (?) LIMIT ? + 1
    [["1"],["2"]]
INSERT INTO t VALUES (?), (?) ORDER BY (#1 > ?) DESC, #1 LIMIT 1
    Binder Error: Cannot compare values of type VARCHAR and type BIGINT - an explicit cast is required
INSERT INTO t VALUES (?), (?) ORDER BY #1 DESC LIMIT ?
    [["2"]]
WITH c AS (SELECT ? + 1 x) INSERT INTO t VALUES (?)
    [["6"]]
INSERT INTO t WITH c AS (SELECT ? + 1 x) SELECT * FROM (VALUES (?))
    [["6"]]
INSERT INTO t SELECT * FROM (VALUES (?), (?)) WHERE #1 + ? > 0
    [["1"],["2"]]
INSERT INTO t VALUES ((SELECT ? + 1)), (?)
    [["2147483647"],["6"]]
INSERT INTO t VALUES (?) UNION ALL SELECT ? + 1
    Conversion Error: Type INT64 with value 2147483648 can't be cast because the value is out of range for the destination type INT32
INSERT INTO t VALUES (?, ?) ON CONFLICT DO UPDATE SET b = excluded.b + ?
    Conversion Error: Type INT64 with value 2147483652 can't be cast because the value is out of range for the destination type INT32
INSERT INTO t VALUES (?, ?) ON CONFLICT DO UPDATE SET b = excluded.b WHERE ? + 1 > 0
    [["1","5"]]
INSERT INTO t VALUES (?, ?) ON CONFLICT DO UPDATE SET b = excluded.b WHERE excluded.b > ?
    Binder Error: Cannot compare values of type VARCHAR and type BIGINT - an explicit cast is required
INSERT INTO t VALUES (?, ?) ON CONFLICT DO NOTHING
    [["1","0"],["2","5"]]
INSERT INTO t VALUES (?, ?), (?, ?)
    [["1","5"],["2","6"]]
