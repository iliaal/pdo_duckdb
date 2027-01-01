--TEST--
pdo_duckdb: values of a prepared INSERT follow table changes, errors and transactions
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
$rows = fn() => json_encode($db->query('SELECT COLUMNS(*)::VARCHAR FROM t ORDER BY rowid')->fetchAll(PDO::FETCH_NUM));
$try = function (PDOStatement $insert, ?array $values) {
    try {
        $insert->execute($values);
        echo "stored\n";
    } catch (PDOException $e) {
        echo strtok($e->errorInfo[2], "\n"), "\n";
    }
};

echo "-- the column type changes after prepare()\n";
foreach ([false, true] as $transaction) {
    $db->exec('CREATE OR REPLACE TABLE t (a INTEGER, b INTEGER)');
    $insert = $db->prepare('INSERT INTO t VALUES (?, ?)');
    $insert->execute(['05', '05']);
    if ($transaction) {
        $db->beginTransaction();
    }
    $db->exec('ALTER TABLE t ALTER b TYPE VARCHAR');
    $insert->execute(['05', '05']);
    if ($transaction) {
        $db->commit();
    }
    echo $rows(), "\n";
}

echo "-- a value that doesn't convert\n";
foreach ([['INTEGER', 'abc'], ['TINYINT', '300'], ['DATE', '2024-02-30'], ['TIMETZ', '99999999.994'],
        ['UNION(i INTEGER, s DATE)', 'x']] as [$type, $bad]) {
    $db->exec("CREATE OR REPLACE TABLE t (a INTEGER, b $type)");
    $insert = $db->prepare('INSERT INTO t VALUES (?, ?)');
    $try($insert, ['1', $bad]);
    $insert->execute(['2', null]);
    echo $type, ' ', $rows(), "\n";
}

echo "-- the same in a transaction\n";
foreach (['abc', true] as $bad) {
    $db->exec('CREATE OR REPLACE TABLE t (a INTEGER, b UNION(i INTEGER, s DATE))');
    $insert = $db->prepare('INSERT INTO t VALUES (?, ?)');
    $db->beginTransaction();
    $insert->execute(['1', null]);
    $insert->bindValue(1, '2');
    $insert->bindValue(2, $bad, is_bool($bad) ? PDO::PARAM_BOOL : PDO::PARAM_STR);
    $try($insert, null);
    $try($insert, ['3', null]);
    $db->rollBack();
}

echo "-- a missing value\n";
$db->exec('CREATE OR REPLACE TABLE t (a INTEGER, b INTEGER)');
$insert = $db->prepare('INSERT INTO t VALUES (?, ?)');
$try($insert, ['1']);
echo $rows(), "\n";

echo "-- other statements\n";
$insert->execute(['1', '2']);
$db->prepare('UPDATE t SET a = ? WHERE b = ?')->execute(['7', '2']);
echo $rows(), "\n";
$db->prepare('DELETE FROM t WHERE b = ?')->execute(['2']);
echo $rows(), "\n";
?>
--EXPECTF--
-- the column type changes after prepare()
[["5","5"],["5","05"]]
[["5","5"],["5","05"]]
-- a value that doesn't convert
Conversion Error: Could not convert string 'abc' to INT32
INTEGER [["2",null]]
Conversion Error: Could not convert string '300' to INT8
TINYINT [["2",null]]
Conversion Error: date field value out of range: "2024-02-30"
DATE [["2",null]]
Conversion Error: time field value out of range: "99999999.994", expected format is ([YYYY-MM-DD ]HH:MM:SS[.MS])
TIMETZ [["2",null]]
Conversion Error: Type VARCHAR can't be cast as UNION(i INTEGER, s DATE). VARCHAR can't be implicitly cast to any of the union member types: INTEGER, DATE
UNION(i INTEGER, s DATE) [["2",null]]
-- the same in a transaction
Conversion Error: Type VARCHAR can't be cast as UNION(i INTEGER, s DATE). VARCHAR can't be implicitly cast to any of the union member types: INTEGER, DATE
TransactionContext Error: Current transaction is aborted (please ROLLBACK)
Conversion Error: Type BOOLEAN can't be cast as UNION(i INTEGER, s DATE). BOOLEAN can't be implicitly cast to any of the union member types: INTEGER, DATE
TransactionContext Error: Current transaction is aborted (please ROLLBACK)
-- a missing value
Invalid Input Error: Values were not provided for the following %s
[]
-- other statements
[["7","2"]]
[]
