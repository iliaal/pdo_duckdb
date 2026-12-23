--TEST--
pdo_duckdb: a value that ENUM, UNION, BIGNUM, GEOMETRY, VARIANT or VARCHAR can't hold leaves the appender and its rows alone
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:') : new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$cases = [
    "ENUM('new', 'paid')" => ['paid', ['lost', '', "paid\0", 1, 1.5, true, "\xff"]],
    'UNION(i INTEGER, s VARCHAR)' => ['text', [7, 1.5, false, "\xff"]],
    'UNION(i INTEGER)' => [null, ['7']],
    'BIGNUM' => [12, ['12x', true, NAN, "\xff"]],
    'GEOMETRY' => ['POINT (1 2)', ['POINT (1', 3, "\xff"]],
    'VARIANT' => [5, ["\xff"]],
    'JSON' => ['[1]', ["[\"\xff\"]"]],
    // Truncated, overlong, surrogate and past U+10FFFF, then the last code point.
    'VARCHAR' => ["\u{10FFFF}\0\u{E9}", ["ab\xc3", "\xc0\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80"]],
];
$n = 0;
foreach ($cases as $type => [$good, $bad]) {
    $n++;
    $db->exec("CREATE TABLE t$n (id INTEGER, v $type)");
    $app = $db->duckdbAppender("t$n");
    echo "$type\n";
    $app->appendRow(1, $good);
    foreach ($bad as $value) {
        try {
            $app->appendRow(2, $value);
            echo "  accepted\n";
        } catch (Throwable $e) {
            // DuckDB words the reason differently in 1.5 and 2.0; raw JSON shows as is.
            $reason = preg_replace('/^(Failed to append value: )[^{].+/s', '$1...', $e->getMessage());
            echo '  ', get_class($e), ': ', $reason, "\n";
        }
    }
    try {
        $app->appendRow(3, $good);
        $app->close();
    } catch (Throwable $e) {
        echo '  LOST: ', $e->getMessage(), "\n";
    }
    $rows = $db->query("SELECT id, v::VARCHAR FROM t$n ORDER BY id")->fetchAll(PDO::FETCH_NUM);
    echo '  rows ', json_encode($rows), "\n";
}
?>
--EXPECT--
ENUM('new', 'paid')
  PDOException: Failed to append value: ...
  PDOException: Failed to append value: ...
  PDOException: Failed to append value: ...
  PDOException: Failed to append value: ...
  PDOException: Failed to append value: ...
  PDOException: Failed to append value: ...
  TypeError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid UTF-8
  rows [[1,"paid"],[3,"paid"]]
UNION(i INTEGER, s VARCHAR)
  PDOException: Failed to append value: ...
  PDOException: Failed to append value: ...
  PDOException: Failed to append value: ...
  TypeError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid UTF-8
  rows [[1,"text"],[3,"text"]]
UNION(i INTEGER)
  PDOException: Failed to append value: ...
  rows [[1,null],[3,null]]
BIGNUM
  PDOException: Failed to append value: ...
  PDOException: Failed to append value: ...
  PDOException: Failed to append value: ...
  TypeError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid UTF-8
  rows [[1,"12"],[3,"12"]]
GEOMETRY
  PDOException: Failed to append value: ...
  PDOException: Failed to append value: ...
  TypeError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid UTF-8
  rows [[1,"POINT (1 2)"],[3,"POINT (1 2)"]]
VARIANT
  TypeError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid UTF-8
  rows [[1,"5"],[3,"5"]]
JSON
  TypeError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid UTF-8
  rows [[1,"[1]"],[3,"[1]"]]
VARCHAR
  TypeError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid UTF-8
  TypeError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid UTF-8
  TypeError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid UTF-8
  TypeError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid UTF-8
  rows [[1,"\udbff\udfff\u0000\u00e9"],[3,"\udbff\udfff\u0000\u00e9"]]
