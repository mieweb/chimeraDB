# `chimera/` — everything ChimeraDB actually is

This directory is the whole product. Everything outside it (`mariadb-server/`,
`mariadb-10.11/`, `mongodb/`) is unmodified third-party source: two host servers we build
against and one black-box reference. **Nothing in those trees is ever edited** — the only
link between them and this directory is a regenerable symlink created by
[scripts/link-plugin.sh](scripts/link-plugin.sh).

The organizing principle: *one subdirectory per layer of the architecture diagram in the
[root README](../README.md#what-it-is)*, plus scripts and tests that cut across all of them.

| Directory | What anchors it |
|---|---|
| [plugin/chimera_mongo/](plugin/chimera_mongo/) | The Mongo head |
| [translator/](translator/) | The brain, shared by both heads |
| [sql/](sql/) | The storage conventions |
| [scripts/](scripts/) | Every action, replayable |
| [tests/](tests/) | Proof, at three levels |
| [cli/](cli/) | The one command an installed user runs |
| [packaging/](packaging/) | Reaching a machine that is not this one |

[VERSION](VERSION) is the one loose file, and it is loose on purpose: it is the single
version string, read by the plugin's `buildInfo`, by package names, by the formula and by
image tags. Nothing else may hold a copy.

## `plugin/chimera_mongo/`

The MongoDB wire-protocol listener, built as a MariaDB **daemon plugin** — it runs inside
`mariadbd`, in-process, so a document write and its projected columns and its oplog row all
commit in one InnoDB transaction. This is the only code that knows about sockets, OP_MSG
framing, cursors, and command dispatch; it delegates every question of *meaning* to the
translator. It is symlinked into each server tree's `plugin/` directory at build time so
the server's own CMake picks it up, which is why it never needs an upstream patch.

## `translator/`

A standalone C++ library with no MariaDB dependency, so it can be unit-tested without a
server. It owns the four conversions ChimeraDB lives or dies by: BSON ⇄ canonical Extended
JSON (the on-disk encoding), `_id` ⇄ the `VARBINARY` primary key, Mongo filter documents ⇒
parameterized SQL `WHERE` clauses, and update operators ⇒ a rewritten document. Both heads
use it — the wire plugin and the `mongo('…')` SQL gateway — which is what makes the two
languages provably equivalent instead of merely similar.

## `sql/`

The relational conventions expressed as SQL you can read: the `chimera_meta` catalog, the
shape of a collection table, the oplog table, the trigger templates that capture raw-SQL
writes, and the stored procedures a DBA calls to add a projection. Keeping these as plain
`.sql` files rather than strings inside C++ means a DBA can inspect, diff, and apply them
by hand — the storage model is documentation, not an implementation detail.

## `scripts/`

The executable definition of every build, run, and test action, so CI and humans invoke the
exact same thing (ground rule 3). Every script takes `--server 10.11|11.8` because every
claim must hold on both LTS lines (ground rule 4). Runtime state — datadirs, pidfiles, logs
— lands in `chimera/.run/`, which is gitignored.

## `tests/`

Three levels, deliberately separate. `unit/` tests the translator with no server running.
`differential/` runs identical operations against ChimeraDB and against the real `mongod`
reference and diffs the results — the reference decides what "MongoDB-compatible" means, so
we never have to guess. `meteor/` is the acceptance bar: a stock Meteor todos app that must
run reactively on default settings, whichever reactivity driver its release prefers —
oplog tailing for 3.4 and earlier, change streams for 3.5 and later. Both are served from
the same oplog table, which is the return on having put it behind triggers.

---

## Exact vector search

See the [shell example](../README.md#exact-vector-search). Use an existing
InnoDB collection with a single `VARBINARY` primary key named `_id`. Creating or
dropping a search definition requires `ALTER` and `INDEX`. Queries require
`SELECT`, including when fetching another batch from a cursor.

- `createSearchIndexes` accepts one definition with one vector field per call.
  Use a name of 1–128 UTF-8 bytes or omit it for `default`. Repeating the same
  definition returns the same ID. To change it, first run
  `db.runCommand({dropSearchIndex: "parts", name: "parts_cosine"})`.
  Definitions live in `chimera_meta.vector_indexes`, separate from `listIndexes`.
  Collection and database drops through the MongoDB protocol remove them.
  Before a raw SQL table rename or drop, remove its definitions explicitly.
  Coordinate DDL with definition changes to avoid reusing stale metadata.
- Put `$vectorSearch` first. Specify `index`, the matching `path`, `exact: true`,
  a positive integer `limit` and a numeric `queryVector` of 1–4096 dimensions.
  Dotted paths work. An unknown index returns no hits. A mismatched path or
  dimension, a filter or `numCandidates` raises an error. Use an immediately
  following `$project` to expose `{ $meta: "vectorSearchScore" }` in a top-level
  field. Otherwise results contain the original documents.
- Components must convert to finite float32 values. Scoring accumulates in
  double precision. Invalid stored vectors are skipped. Cosine requires
  nonzero length and scores `(1 + cosine) / 2`. Euclidean scores
  `1 / (1 + squared distance)`. Dot product scores `max(0, (1 + dot) / 2)`.
  Normalize dot-product inputs to keep scores in the range 0–1. Ties use
  ascending encoded `_id` bytes, including at the limit.
- A scan reads pages of 64 documents in a repeatable-read snapshot. The heap
  holds at most `limit` matching documents. Large limits can still require
  substantial memory. An existing SQL transaction must use repeatable read.

Run the following against an isolated development server started with
`--no-auth`. Use the Python environment from [tests/auth/requirements.txt](tests/auth/requirements.txt)
and repeat for both server versions.

```sh
./chimera/scripts/test-vector-search.sh --server 10.11
./chimera/scripts/test-vector-search.sh --server 11.8 --benchmark
```

The tests compare the top 1, 10 and 115 hits against a seeded exhaustive
calculation, with an absolute score tolerance of `1e-6`. Add
`--reference 'mongodb://127.0.0.1:27017/?directConnection=true'` for an
optional [MongoDB deployment with mongot](https://www.mongodb.com/docs/search/self-managed/current/).
The script creates and drops a temporary database on each target. It checks
the same rankings and invalid requests after the reference index catches up.
Error codes can differ. The benchmark reports median end-to-end latency for
seven warm queries and sampled peak RSS of the entire MariaDB process.

## Loading the Mongo head

`run-server.sh` does this automatically once `build-plugin.sh --server <v>` has installed
`chimera_mongo.so` into the server's `lib/plugin/`, but the flags are worth knowing:

```sh
mariadbd --plugin-maturity=experimental \
         --plugin-load-add=chimera_mongo \
         --chimera-mongo-bind=127.0.0.1 \
         --chimera-mongo-port=27018
```

`--plugin-maturity=experimental` is **not optional**. The plugin honestly declares itself
`MariaDB_PLUGIN_MATURITY_EXPERIMENTAL`, and mariadbd's default floor is `gamma`, so without
the flag the library is refused — and because the refusal happens before its system
variables register, `--chimera-mongo-port` then reads as an unknown variable and the server
aborts startup entirely. A confusing cascade from one missing flag.

`chimera_mongo_auth=ON` is the default. Anonymous connections may only handshake,
ping, authenticate, or log out; a fresh installation with no credentials fails
closed for every data command. Listener settings are startup-only.

### Mongo authentication and TLS

Mongo usernames map to **the same named MariaDB account**, with an explicitly selected
account host (default `localhost`). SCRAM needs a separate verifier; an existing SQL
password hash cannot supply it. The passwords can differ, and changing one does not
change the other. Mongo `createUser`/role-management commands are not implemented;
SQL administrators provision, rotate, and revoke credentials with the helper below.

First create an ordinary SQL account and grant its application access:

```sql
CREATE USER 'alice'@'localhost' IDENTIFIED BY 'a-separate-sql-password';
GRANT SELECT, INSERT, UPDATE, DELETE, CREATE, DROP, INDEX, ALTER
  ON appdb.* TO 'alice'@'localhost';
```

Install the Mongo password through a SQL administrator connection. The helper prompts
twice, applies RFC 4013 SASLprep, and stores only a random salt, iteration count,
StoredKey and ServerKey in private `chimera_auth.credentials`. No password is passed
in argv or sent to MariaDB. The default PBKDF2 iteration count is 15,000; the helper
accepts `--iterations` from 4,096 to 1,000,000.
New credentials use 28-byte salts for MongoDB C driver compatibility. Credentials
provisioned by the earlier 16-byte-salt helper must be reprovisioned with their
Mongo password before use with that driver; the verifier cannot be converted
without the password.

```sh
# Debian / Homebrew installed helper:
chimeradb-mongo-user --user alice -- --protocol=socket --user=root
# Source checkout; substitute this instance's SQL socket and mariadb client:
python3 chimera/scripts/mongo-auth.py --user alice --client /path/to/mariadb -- \
  --no-defaults --socket=/path/to/mysql.sock --user=root
mongosh 'mongodb://alice@127.0.0.1:27017/appdb?authSource=admin' --password
```

Use `--auth-db NAME` to choose an authentication database other than `admin`, and
`--sql-host HOST` to select the exact MariaDB account host. This host selects the
mapped SQL account; it is not a client IP filter. The username remains unchanged.
Password rotation repeats the helper command. `--remove --user alice` revokes that
credential. Rotation, deletion, SQL account locking/dropping, and GRANT revocation
remove access from existing connections on their next data command. Reconnect after
rotation; revocation does not interrupt a command already executing. Already materialized
SQL results retain the opening statement's authorization until their cursor closes. Revoke the
credential before recycling a dropped SQL account name.

Authorization uses MariaDB's global, database and table grants, including the account's
default SQL role. The SQL `mongo()` gateway preserves the caller's active role.
Collection reads require `SELECT`; writes require the corresponding `INSERT`,
`UPDATE` or `DELETE` grants (read-modify-write operations also need `SELECT`), creation
requires `CREATE`, drops require `DROP`, and index changes require `ALTER` and `INDEX`.
Implicit collection creation requires `CREATE` too. Column-only grants are not enough
for a whole-document collection operation. A raw oplog reader needs explicit `SELECT`
on `chimera_meta.oplog`, since that stream contains events from every database.
Database and collection listings filter inaccessible objects. Views and internal
schemas are accessed through the restricted SQL gateway, not collection commands.

The engine's internal catalog/trigger session stays private. `chimeraSql` and `$sql`
execute in a separate THD with the authenticated user's native SQL privileges; users
need no grants on engine metadata or the credential store. Cursors are bound to their
user, authentication database and credential revision, including materialized SQL
results. Authentication uses `saslStart`/`saslContinue` and advertises only
`SCRAM-SHA-256`. Speculative authentication safely falls back to ordinary SASL;
SCRAM-SHA-1, X.509 login and Mongo role administration are not advertised.

Collection data access holds native metadata locks while validating and using
the base table, preventing concurrent SQL DDL from substituting a view with
engine privileges. Collection cursors recheck `SELECT` on `getMore`, including
collections whose names begin with `$cmd.`; the materialized SQL-cursor exception
uses private cursor metadata. Change streams compare namespace bytes exactly,
even when an existing oplog uses a case-insensitive collation.

For encrypted connections, set both of these startup options:

```ini
[mariadb]
chimera-mongo-tls-cert=/etc/chimeradb/server-chain.pem
chimera-mongo-tls-key=/etc/chimeradb/server-key.pem
```

The key must be readable by the MariaDB service account. With those options, every
Mongo connection requires TLS 1.2 or newer; there is no mixed plaintext/TLS mode.
An incomplete TLS handshake is closed after 15 seconds overall, including clients
that continue sending partial records. Established connections have no handshake
deadline.
Clients verify the server certificate normally:

```sh
mongosh 'mongodb://alice@db.example:27017/appdb?authSource=admin&tls=true&directConnection=true' \
  --password --tlsCAFile /path/to/ca.pem
CHIMERA_MONGO_TLS_CA=/path/to/ca.pem chimeradb status --protocol=socket --user=root
```

For public CAs the health probe accepts `CHIMERA_MONGO_TLS=ON`; optional
`CHIMERA_MONGO_TLS_SERVER_NAME` specifies the certificate name when probing through
a tunnel. Certificate and hostname verification are always enabled.

`chimera_mongo_bind` still defaults to `127.0.0.1`. A non-loopback bind requires
**both authentication and TLS**, unless `chimera_mongo_insecure_bind=ON` explicitly
acknowledges the missing protection and logs a warning. An unauthenticated non-loopback
listener still refuses `chimeraSql`/`$sql`. `chimera_mongo_auth=OFF` is an explicit,
logged development compatibility mode that gives anyone reaching the port full
collection access. The legacy differential/feature suite uses that mode on loopback;
normal source startup and packages require authentication.

Acceptance on either supported server series:

```sh
python3 -m venv chimera/.run/auth-venv
chimera/.run/auth-venv/bin/pip install -r chimera/tests/auth/requirements.txt
CHIMERA_AUTH_PYTHON="$PWD/chimera/.run/auth-venv/bin/python" \
  chimera/scripts/test-mongo-auth.sh --server 11.8
# Repeat with --server 10.11. Requires mongosh and openssl on PATH.
```

The acceptance script uses development fixtures and restarts the selected development
instance. Its raw-wire tests exercise malformed/out-of-order authentication; PyMongo
and mongosh exercise default negotiation, authorization, revocation and verified TLS.

Two build facts follow from living inside the server tree. MariaDB 10.11 compiles its whole
tree as C++11, so the plugin target sets `CXX_STANDARD 17` on itself to link the translator.
And `my_global.h` defines a macro named `array_elements`, which will silently mangle any C++
symbol of that name — the reason the translator's equivalent is called `array_values`, and a
good reason to keep `chimera_mongo.cc` the only file in the plugin that includes MariaDB
headers.

---

## The storage model, exactly

The [root README](../README.md#what-it-is) explains *why* a collection is a table. This is
*what* that means in DDL — the convention every later milestone writes against.

A Mongo database is a MariaDB database; a collection is a table:

```sql
CREATE TABLE <db>.<coll> (
  _id VARBINARY(255) NOT NULL PRIMARY KEY,   -- canonical id bytes from the translator (M2.3)
  doc JSON NOT NULL                          -- the whole document, canonical Extended JSON (D5)
) ENGINE=InnoDB;
```

`_id` is `VARBINARY` because Mongo ids are not all strings — ObjectIds are 12 raw bytes,
and binary comparison gives one deterministic ordering for every id type. MariaDB's `JSON`
is an alias for `LONGTEXT` plus an automatic `JSON_VALID` check constraint, so `doc` cannot
become invalid JSON no matter which head writes it. Only the catalog
([sql/catalog.sql](sql/catalog.sql)) records that the table is a collection; everything else
about it is already in `information_schema`.

The key bytes are a one-byte type tag followed by the id itself
([translator/src/id.cpp](translator/src/id.cpp)):

| Tag | Id type | Encoding |
|---|---|---|
| `0x07` | ObjectId | the 12 raw bytes, unchanged |
| `0x02` | string | UTF-8 bytes (Meteor's default random ids) |
| `0x12` | integer | 8 bytes, big-endian, sign bit flipped |

Big-endian with a flipped sign bit makes byte order *be* numeric order, so the InnoDB
primary key sorts integer ids correctly. `int32` and `int64` share one tag deliberately:
`1` and `NumberLong(1)` must be the same key, or a collection could hold two documents
Mongo considers duplicates. The cost is that an integral id decodes back as `int64`.

Extended JSON's type wrappers are just more JSON, so their `$`-prefixed keys are reachable
with quoted path members — a canonical date lives at
`$.createdAt."$date"."$numberLong"`.

Projections come in two directions (D3/D10):

| Direction | DDL | Guarantee |
|---|---|---|
| `forward` (default) | `ADD COLUMN c … AS (JSON_VALUE(doc,'$.path')) PERSISTENT \| VIRTUAL` | Engine-enforced. Direct writes are rejected (`ERROR 1906`), so the column physically cannot drift |
| `bidirectional` | real column + `BEFORE INSERT`/`BEFORE UPDATE` triggers | `UPDATE t SET c = …` is written through into `doc`; if one statement changes both, the document wins |

Two behaviors worth knowing before you design a projection, both demonstrated by
[scripts/demo-m1.sh](scripts/demo-m1.sh):

- **`PERSISTENT` cannot be added with `ALGORITHM=INSTANT`** (`ERROR 1845`). That refusal is
  the feature: the table rebuild is what materializes the column for every existing
  document. `VIRTUAL` columns *are* instant, because nothing is stored.
- **Type mismatches follow `sql_mode`, not a ChimeraDB policy.** Under MariaDB's default
  strict mode the `ALTER` fails outright; under a permissive `sql_mode` you get warning
  1366 and MariaDB's ordinary coercion.

---

## Speaking the other language

Each client can reach the other's dialect without leaving its own connection. Both routes
are demonstrated end to end by [scripts/demo-gateways.sh](scripts/demo-gateways.sh).

### SQL from a mongo client

`chimeraSql` runs a statement and returns its rows as documents, one document per row, in an
ordinary cursor — so a driver needs no special handling for it:

```js
db.runCommand({chimeraSql: "SELECT sku, qty FROM shop.parts WHERE qty < 5"})
// { cursor: { firstBatch: [ { sku: "bolt", qty: 3 } ], id: 0, ns: "shop.$cmd.chimeraSql" }, ok: 1 }
```

The same statement can be the *source* of an aggregation, which is the useful form: SQL does
the join, the pipeline does the reshaping.

```js
db.aggregate([
  {$sql: "SELECT o.id, c.name FROM orders o JOIN customers c ON c.id = o.customer_id"},
  {$sort: {name: 1}},
  {$limit: 10}
])
```

`{$sql: …}` must be the first stage — it produces the documents, so there is nothing for it
to read if a stage ran before it — and `$match` is not available after it. Filtering belongs
in the `WHERE` clause, which is the reason to reach for the stage at all.

Numbers come back as numbers and `NULL` comes back as `null`. `DECIMAL` is the deliberate
exception: it arrives as a string, because turning it into a double would throw away the
precision it was chosen for.

**SQL gateway writes are refused by default**, in addition to the authenticated
account's native SQL grants:

```js
db.runCommand({chimeraSql: "DELETE FROM shop.parts"})
// { ok: 0, code: 13, codeName: "Unauthorized",
//   errmsg: "the SQL gateway is read-only; 'DELETE' needs SET GLOBAL chimera_mongo_sql_writes = ON" }
```

A DBA opens the door from the SQL side with `SET GLOBAL chimera_mongo_sql_writes = ON`. The
refusal is enforced twice: a keyword whitelist, and the server's own
`START TRANSACTION READ ONLY`. Neither alone is enough — a read-only transaction does not
stop DDL, because `CREATE`/`DROP` commit implicitly before they run, and a keyword check
cannot know what a view or a trigger does.

### mongosh from a SQL client

`mongo()` takes a statement copied straight out of a shell session:

```sql
CREATE FUNCTION mongo RETURNS STRING SONAME 'chimera_mongo.so';   -- once per datadir

USE shop;
SELECT mongo("db.parts.findOne({sku: 'bolt'})");
SELECT mongo("db.parts.updateOne({sku: 'bolt'}, {$set: {qty: 11}})");
SELECT mongo('shop', 'db.parts.countDocuments({})');              -- explicit database
```

The one-argument form uses the database you are already `USE`-ing; the two-argument form
names it. Supported verbs: `find`, `findOne`, `insertOne`, `insertMany`, `updateOne`,
`updateMany`, `replaceOne`, `deleteOne`, `deleteMany`, `countDocuments`, `aggregate`.
The second argument of `find`/`findOne` is a projection; sorting and paging are
`aggregate`'s job here, because a chained `.sort()` is a method call and this is a gateway,
not a JavaScript engine.

The result is Extended JSON: an array for `find`/`aggregate` (the whole result — the cursor
is drained, because a SQL caller has no way to ask for the rest), a document or `null` for
`findOne`, a plain number for `countDocuments`, and the command's own reply for a write. A
failed write raises a SQL error rather than returning a document that says it failed.

Every verb is turned into the same command document a driver would have sent and dispatched
through the same handlers, so a write from here takes the same locks and produces the same
single oplog entry. The gateway adds a spelling, not a second implementation.

**Quoting.** Arguments accept either quote style, which is what makes both of these work:

| `sql_mode` | Write it as |
|---|---|
| default | `mongo("db.parts.find({sku: 'bolt'})")` |
| `ANSI_QUOTES` | `mongo('db.parts.find({sku: "bolt"})')` |

Under `ANSI_QUOTES` the double-quoted outer form is an *identifier* to the SQL parser and
fails before `mongo()` ever runs. That is the server's rule, not ChimeraDB's, and it fails
loudly rather than half-working. Naked, unquoted mongo syntax at the SQL prompt would
require forking the server's parser, which ground rule 2 forbids — the string wrapper is the
supported form.

---

Milestone plan and the decisions behind all of this: [chimeraDB-plan.md](../chimeraDB-plan.md).
