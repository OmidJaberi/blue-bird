-- bb-codegen schema migration v1
-- previous: d0544e1f153c7b34c981cb719088dfa5f33274f6105e4788bac58ae8ff96bddd
-- snapshot: [{"version": 1, "kind": "persist.schema", "name": "Task", "table": "tasks", "fields": [{"name": "id", "type": "uuid", "primary_key": true, "auto_generate": true}, {"name": "name", "type": "string", "size": 64}, {"name": "priority", "type": "int", "default": 0}, {"name": "status", "type": "string", "size": 64}], "indexes": []}]
-- rollback: IRREVERSIBLE: rollback may lose data or cannot restore prior values
-- SQLite; apply transactionally with bb-migrate.
ALTER TABLE "tasks" ADD COLUMN "priority" INTEGER DEFAULT 0;
