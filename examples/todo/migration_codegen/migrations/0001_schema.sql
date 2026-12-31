-- bb-codegen schema migration v1
-- previous: root
-- snapshot: [{"version": 1, "kind": "persist.schema", "name": "Task", "table": "tasks", "fields": [{"name": "id", "type": "uuid", "primary_key": true, "auto_generate": true}, {"name": "name", "type": "string", "size": 64}, {"name": "status", "type": "string", "size": 64}], "indexes": []}]
-- rollback: IRREVERSIBLE: rollback may lose data or cannot restore prior values
-- SQLite; apply transactionally with bb-migrate.
CREATE TABLE "tasks" (
    "id" TEXT PRIMARY KEY NOT NULL,
    "name" TEXT,
    "status" TEXT
);
