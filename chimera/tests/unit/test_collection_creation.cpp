// Exercise the real Collection::create boundary with scripted existence
// results. No server is needed: every DDL or metadata helper call is recorded.
#include <doctest/doctest.h>

#include <deque>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "collection.h"
#include "chimera/error.h"
#include "oplog.h"
#include "projection.h"

namespace {
struct Call {
  std::string kind;
  std::string detail;
  const chimera::SqlSession* session;
};

std::deque<bool> existence;
std::vector<Call> calls;
bool target_schema_exists = true;
struct VectorStorage {
  bool in_transaction = false;
  bool repeatable_read = true;
  bool catalog = false;
  std::string table_type = "BASE TABLE";
  std::deque<chimera::ResultSet> pages;
  chimera::ResultSet definition;
} storage;

struct Database {
  Database() {
    existence.clear();
    calls.clear();
    target_schema_exists = true;
    storage = {};
  }

  void exists(bool present) { existence.push_back(present); }

  size_t side_effects() const {
    size_t count = 0;
    for (const auto& call : calls)
      if (call.kind != "exists" && call.kind != "authorize") ++count;
    return count;
  }
};

bool starts_with(const std::string& text, const std::string& prefix) {
  return text.compare(0, prefix.size(), prefix) == 0;
}

bool creates_target_schema(const Call& call) {
  return call.kind == "exec" &&
         starts_with(call.detail, "CREATE DATABASE IF NOT EXISTS `test`");
}
}  // namespace

namespace chimera {
SqlSession::SqlSession() = default;
SqlSession::~SqlSession() = default;
SqlSession::TableLock::~TableLock() = default;

ResultSet SqlSession::query(const std::string& statement) {
  if (starts_with(statement, "SELECT TABLE_TYPE, ENGINE FROM")) {
    calls.push_back({"type", statement, this});
    return {{}, {{storage.table_type, "InnoDB"}}};
  }
  if (starts_with(statement, "SELECT DATA_TYPE FROM information_schema.COLUMNS")) {
    calls.push_back({"column", statement, this});
    return {{}, {{"varbinary"}}};
  }
  if (starts_with(statement, "SELECT COLUMN_NAME FROM information_schema.STATISTICS")) {
    calls.push_back({"key", statement, this});
    return {{}, {{"_id"}}};
  }
  if (starts_with(statement, "SELECT HEX(_id), doc FROM")) {
    calls.push_back({"scan", statement, this});
    REQUIRE(storage.in_transaction);
    REQUIRE_FALSE(storage.pages.empty());
    auto page = std::move(storage.pages.front());
    storage.pages.pop_front();
    return page;
  }
  if (starts_with(statement, "SELECT vector_path,")) {
    calls.push_back({"lookup", statement, this});
    if (!storage.catalog) throw namespace_not_found("missing vector catalog");
    return storage.definition;
  }
  REQUIRE(starts_with(statement, "SELECT 1 FROM information_schema.TABLES WHERE TABLE_SCHEMA = "));
  REQUIRE_FALSE(existence.empty());
  calls.push_back({"exists", statement, this});
  const bool present = existence.front();
  existence.pop_front();
  ResultSet result;
  if (present) result.rows = {{"1"}};
  return result;
}

void SqlSession::exec(const std::string& statement) {
  calls.push_back({"exec", statement, this});
  if (starts_with(statement, "START TRANSACTION")) {
    REQUIRE_FALSE(storage.in_transaction);
    storage.in_transaction = true;
  }
  if (starts_with(statement, "CREATE TABLE IF NOT EXISTS chimera_meta.vector_indexes"))
    storage.catalog = true;
  if (!storage.catalog && (starts_with(statement, "INSERT INTO chimera_meta.vector_indexes") ||
                           starts_with(statement, "DELETE FROM chimera_meta.vector_indexes")))
    throw namespace_not_found("missing vector catalog");
  // Model the security boundary: CREATE TABLE cannot recreate a schema that
  // disappeared. A privileged CREATE DATABASE would recreate it and make the
  // disappearance regression fail instead of returning NamespaceNotFound.
  if (creates_target_schema(calls.back())) target_schema_exists = true;
  if (starts_with(statement, "CREATE TABLE IF NOT EXISTS `test`.`items` ") &&
      !target_schema_exists)
    throw namespace_not_found("database disappeared after preparation");
}

bool SqlSession::in_transaction() const { return storage.in_transaction; }
bool SqlSession::has_repeatable_read() const { return storage.repeatable_read; }
void SqlSession::commit() {
  calls.push_back({"commit", "", this});
  storage.in_transaction = false;
}
void SqlSession::rollback() {
  calls.push_back({"rollback", "", this});
  storage.in_transaction = false;
}

std::string SqlSession::quote(std::string_view text) const {
  std::string result = "'";
  for (const char c : text) {
    if (c == '\'') result += '\'';
    result += c;
  }
  return result + "'";
}

void install_projection_support(SqlSession& sql) {
  calls.push_back({"projection", "", &sql});
}

void install_oplog_triggers(SqlSession& sql, const Namespace& ns) {
  calls.push_back({"triggers", ns.text(), &sql});
}

std::string quote_identifier(std::string_view name) {
  return "`" + std::string(name) + "`";
}

// Collection.cc also contains the data methods. Satisfy their SQL symbols at
// link time, but fail explicitly if a creation test reaches any of them.
std::string SqlSession::quote_binary(const uint8_t*, size_t) const {
  throw std::logic_error("creation unexpectedly quoted binary data");
}
std::string SqlSession::render(std::string_view, const std::vector<Param>&) const {
  throw std::logic_error("creation unexpectedly rendered a data statement");
}
uint64_t SqlSession::affected_rows() const {
  if (!calls.empty() && starts_with(calls.back().detail, "DELETE FROM chimera_meta.vector_indexes"))
    return storage.definition.rows.size();
  throw std::logic_error("creation unexpectedly inspected affected data rows");
}
std::unique_ptr<SqlSession::TableLock> SqlSession::lock_table(
    const std::string& db, const std::string& table, bool) {
  calls.push_back({"lock", db + "." + table, this});
  return std::unique_ptr<TableLock>(new TableLock(nullptr, nullptr));
}
}  // namespace chimera

using namespace chimera;

TEST_CASE("existing collection does not require CREATE for an idempotent creation check") {
  Database database;
  SqlSession sql;
  Collection collection(sql, {"test", "items"});
  database.exists(true);
  bool checked_create = false;

  CHECK_NOTHROW(collection.create(false, [&] {
    checked_create = true;
    throw unauthorized("this account can write but cannot create");
  }));

  CHECK_FALSE(checked_create);
  CHECK(database.side_effects() == 0);
  REQUIRE(calls.size() == 1);
  CHECK(calls[0].kind == "exists");
  CHECK(existence.empty());
}

TEST_CASE("missing collection rejects CREATE before any metadata or DDL side effect") {
  Database database;
  SqlSession sql;
  Collection collection(sql, {"test", "items"});
  database.exists(false);
  unsigned checked_create = 0;

  try {
    collection.create(false, [&] {
      ++checked_create;
      CHECK(database.side_effects() == 0);
      calls.push_back({"authorize", "denied", &sql});
      throw unauthorized("CREATE is denied");
    });
    FAIL("a missing collection was created without CREATE authorization");
  } catch (const TranslatorError& error) {
    CHECK(error.code() == 13);
    CHECK(error.code_name() == "Unauthorized");
  }

  CHECK(checked_create == 1);
  CHECK(database.side_effects() == 0);
  REQUIRE(calls.size() == 2);
  CHECK(calls[0].kind == "exists");
  CHECK(calls[1].kind == "authorize");
  CHECK(existence.empty());
}

TEST_CASE("allowed CREATE authorization precedes collection and metadata creation") {
  Database database;
  SqlSession sql;
  Collection collection(sql, {"test", "items"});
  database.exists(false);
  unsigned checked_create = 0;

  CHECK_NOTHROW(collection.create(false, [&] {
    ++checked_create;
    CHECK(database.side_effects() == 0);
    calls.push_back({"authorize", "allowed", &sql});
  }));

  CHECK(checked_create == 1);
  REQUIRE(calls.size() > 2);
  CHECK(calls[0].kind == "exists");
  CHECK(calls[1].kind == "authorize");
  bool created_table = false;
  bool installed_projection = false;
  bool installed_triggers = false;
  for (size_t i = 2; i < calls.size(); ++i) {
    const auto& call = calls[i];
    CHECK(call.session == &sql);
    CHECK_FALSE(creates_target_schema(call));
    if (call.kind == "exec" && starts_with(call.detail, "CREATE TABLE IF NOT EXISTS `test`.`items` "))
      created_table = true;
    if (call.kind == "projection") installed_projection = true;
    if (call.kind == "triggers") {
      CHECK(call.detail == "test.items");
      installed_triggers = true;
    }
  }
  CHECK(created_table);
  CHECK(installed_projection);
  CHECK(installed_triggers);
  CHECK(existence.empty());
}

TEST_CASE("schema disappearing after preparation is never recreated by the collection adapter") {
  Database database;
  SqlSession sql;
  Collection collection(sql, {"test", "items"});
  database.exists(false);
  bool prepared = false;

  try {
    collection.create(false, [&] {
      CHECK(database.side_effects() == 0);
      CHECK(target_schema_exists);
      prepared = true;
      calls.push_back({"authorize", "table CREATE allowed; schema exists", &sql});
      // Table-level CREATE permits a new collection in this existing schema.
      // Concurrent DROP DATABASE then removes it before the adapter's DDL.
      target_schema_exists = false;
    });
    FAIL("the collection adapter recreated a schema after preparation");
  } catch (const TranslatorError& error) {
    CHECK(error.code() == 26);
    CHECK(error.code_name() == "NamespaceNotFound");
  }

  CHECK(prepared);
  CHECK_FALSE(target_schema_exists);
  unsigned table_attempts = 0;
  for (const auto& call : calls) {
    CHECK_FALSE(creates_target_schema(call));
    CHECK(call.kind != "triggers");
    if (call.kind == "exec" && starts_with(call.detail, "CREATE TABLE IF NOT EXISTS `test`.`items` "))
      ++table_attempts;
  }
  CHECK(table_attempts == 1);
  CHECK(existence.empty());
}

TEST_CASE("collection disappearing after an earlier existence check still requires CREATE") {
  Database database;
  SqlSession sql;
  Collection collection(sql, {"test", "items"});
  database.exists(true);   // The command's earlier existence probe sees a table.
  database.exists(false);  // Concurrent DROP happens before actual creation.
  REQUIRE(collection.exists());
  unsigned checked_create = 0;

  CHECK_THROWS_AS(collection.create(false, [&] {
    ++checked_create;
    throw unauthorized("CREATE is denied after concurrent DROP");
  }), TranslatorError);

  CHECK(checked_create == 1);
  CHECK(database.side_effects() == 0);
  REQUIRE(calls.size() == 2);
  CHECK(calls[0].kind == "exists");
  CHECK(calls[1].kind == "exists");
  CHECK(existence.empty());
}

TEST_CASE("explicit create reports an existing namespace without CREATE side effects") {
  Database database;
  SqlSession sql;
  Collection collection(sql, {"test", "items"});
  database.exists(true);
  bool checked_create = false;

  try {
    collection.create(true, [&] { checked_create = true; });
    FAIL("explicit create accepted an existing collection");
  } catch (const TranslatorError& error) {
    CHECK(error.code() == 48);
    CHECK(error.code_name() == "NamespaceExists");
  }
  CHECK_FALSE(checked_create);
  CHECK(database.side_effects() == 0);
  CHECK(existence.empty());
}

TEST_CASE("vector scan seeks past the last key within one read-only snapshot") {
  Database database;
  SqlSession sql;
  Collection collection(sql, {"test", "items"});
  ResultSet page;
  for (int i = 0; i < 64; ++i) page.rows.push_back({std::to_string(i), "{}"});
  page.rows.back()[0] = "02FF00";
  storage.pages.push_back(std::move(page));
  storage.pages.push_back({{}, {{"07FF00", "{}"}}});
  int seen = 0;
  collection.scan_documents([&](Bson) { ++seen; });
  CHECK(seen == 65);
  CHECK(storage.pages.empty());
  CHECK_FALSE(storage.in_transaction);
  REQUIRE(calls.size() == 9);
  CHECK(calls[0].kind == "lock");
  CHECK(calls[0].detail == "test.items");
  CHECK(calls[1].kind == "type");
  CHECK(calls[4].detail == "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
  CHECK(calls[5].detail == "START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY");
  CHECK(calls[6].detail == "SELECT HEX(_id), doc FROM `test`.`items` ORDER BY _id LIMIT 64");
  CHECK(calls[7].detail == "SELECT HEX(_id), doc FROM `test`.`items` "
                           "WHERE _id > UNHEX('02FF00') ORDER BY _id LIMIT 64");
  CHECK(calls[8].kind == "commit");
}

TEST_CASE("vector scan never commits or rolls back a borrowed transaction") {
  Database database;
  SqlSession sql;
  Collection collection(sql, {"test", "items"});
  storage.in_transaction = true;
  storage.pages.push_back({{}, {{"01", "{}"}}});
  SUBCASE("caller has repeatable read") {
    collection.scan_documents([](Bson) {});
    CHECK(calls.back().kind == "scan");
  }
  SUBCASE("caller cannot provide one snapshot") {
    storage.repeatable_read = false;
    CHECK_THROWS_AS(collection.scan_documents([](Bson) {}), TranslatorError);
    CHECK(storage.pages.size() == 1);
  }
  SUBCASE("the consumer throws") {
    CHECK_THROWS_AS(collection.scan_documents([](Bson) { throw std::runtime_error("failed"); }),
                    std::runtime_error);
    CHECK(calls.back().kind == "scan");
  }
  CHECK(storage.in_transaction);
  for (const auto& call : calls) CHECK(call.kind != "exec");
}

TEST_CASE("vector scan releases its own snapshot after failure and refuses views under lock") {
  Database database;
  SqlSession sql;
  Collection collection(sql, {"test", "items"});
  storage.pages.push_back({{}, {{"01", "{}"}}});
  SUBCASE("consumer throws") {
    CHECK_THROWS_AS(collection.scan_documents([](Bson) { throw std::runtime_error("failed"); }),
                    std::runtime_error);
    CHECK(calls.back().kind == "rollback");
  }
  SUBCASE("a view replaced the collection") {
    storage.table_type = "VIEW";
    CHECK_THROWS_AS(collection.scan_documents([](Bson) {}), TranslatorError);
    REQUIRE(calls.size() == 2);
    CHECK(calls.front().kind == "lock");
    CHECK(calls.back().kind == "type");
  }
  CHECK_FALSE(storage.in_transaction);
}

TEST_CASE("search definitions are created lazily and never replace a conflicting definition") {
  Database database;
  SqlSession sql;
  Collection collection(sql, {"test", "items"});
  const VectorIndex index{"embedding", "a.v", 3, "cosine"};
  const std::string id = "123456789012345678901234";
  storage.definition.rows = {{"a.v", "3", "cosine", id}};
  SUBCASE("new catalog and idempotent retry use the stored id") {
    CHECK(collection.create_vector_index(index) == id);
    CHECK(storage.catalog);
    CHECK(collection.create_vector_index(index) == id);
    database.exists(true);
    const auto found = collection.vector_index(index.name);
    REQUIRE(found.has_value());
    CHECK(found->path == index.path);
    CHECK(found->dimensions == index.dimensions);
    CHECK(found->similarity == index.similarity);
  }
  SUBCASE("a different definition already won the insert") {
    storage.catalog = true;
    storage.definition.rows.front()[1] = "4";
    try {
      collection.create_vector_index(index);
      FAIL("conflicting vector index was accepted");
    } catch (const TranslatorError& error) {
      CHECK(error.code() == 85);
    }
  }
  SUBCASE("an older installation has no catalog until a definition is created") {
    database.exists(true);
    CHECK_FALSE(collection.vector_index(index.name).has_value());
    CHECK_FALSE(storage.catalog);
    database.exists(true);
    CHECK_FALSE(collection.drop_vector_index(index.name));
    database.exists(true);
    CHECK_NOTHROW(collection.drop());
    CHECK_NOTHROW(drop_database(sql, "test"));
    CHECK_FALSE(storage.catalog);
  }
  SUBCASE("a missing collection has no search definitions") {
    database.exists(false);
    CHECK_FALSE(collection.vector_index(index.name).has_value());
    CHECK(database.side_effects() == 0);
  }
  SUBCASE("drop collection and database each remove the matching definitions") {
    storage.catalog = true;
    database.exists(true);
    collection.drop();
    CHECK(starts_with(calls.back().detail, "DELETE FROM chimera_meta.vector_indexes"));
    CHECK(calls.back().detail.find("coll_name = ") != std::string::npos);
    drop_database(sql, "test");
    CHECK(starts_with(calls.back().detail, "DELETE FROM chimera_meta.vector_indexes"));
    CHECK(calls.back().detail.find("coll_name = ") == std::string::npos);
  }
  SUBCASE("dropping one named definition reports whether a row matched") {
    storage.catalog = true;
    database.exists(true);
    CHECK(collection.drop_vector_index(index.name));
    CHECK(calls.front().kind == "lock");
    CHECK(calls.back().detail.find("AND index_name = 'embedding'") != std::string::npos);
    storage.definition.rows.clear();
    database.exists(true);
    CHECK_FALSE(collection.drop_vector_index(index.name));
  }
}
