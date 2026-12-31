# Schema migration tutorial

This is an isolated example of generated SQLite migrations, not a replacement
for the Todo app's existing hand-written migration history. From the repository
root, with the developer tools built:

```sh
cd examples/todo/migration_codegen
mkdir scratch-migrations
bb-codegen generate --out scratch-migrations --migrations before/task.schema.json
bb-codegen check --out scratch-migrations --migrations after/task.schema.json
# The check fails: the priority field is missing from history.
bb-codegen generate --out scratch-migrations --migrations after/task.schema.json
bb-codegen generate --out scratch-migrations --migrations indexed/task.schema.json
bb-codegen check --out scratch-migrations --migrations indexed/task.schema.json
bb-migrate up --db tutorial.db --dir scratch-migrations
```

The checked-in `migrations/` contains the expected deterministic result:
initial table creation, a priority column with default zero, and a status
index. The index migration has a down script; the column addition does not,
because undoing it could discard data. No migration is automatically applied
by codegen. Use a new database for this tutorial (not the running Todo app).

See the [codegen documentation](../../../docs/tools/codegen.md#stage-6-database-migrations-sqlite)
for supported changes and safety limitations.
