CREATE TABLE batch_five_rows (
    id INTEGER PRIMARY KEY,
    name TEXT
);

CREATE FUNCTION shipThreeBatchFive(value INTEGER) RETURNS INTEGER AS $$
    SELECT value + 1;
$$ LANGUAGE SQL;

CREATE VIEW batch_five_view AS
    SELECT shipThreeBatchFive(id) FROM batch_five_rows;

SELECT shipThreeBatchFive(2);
