-- bb-codegen schema migration v1
-- previous: c5aa22f9ce7f1a52baa607fe8662ddf951a52140148bcb406172fdfb00b91c35
-- snapshot: [{"version": 1, "kind": "persist.schema", "name": "Task", "table": "tasks", "fields": [{"name": "id", "type": "uuid", "primary_key": true, "auto_generate": true}, {"name": "name", "type": "string", "size": 64}, {"name": "priority", "type": "int", "default": 0}, {"name": "status", "type": "string", "size": 64}], "indexes": [{"name": "tasks_status_idx", "fields": ["status"]}]}]
-- rollback: see matching file in down/ (manual, transaction required)
-- SQLite; apply transactionally with bb-migrate.
CREATE INDEX "tasks_status_idx" ON "tasks" ("status");
