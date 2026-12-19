#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "chimera/bson.h"
#include "chimera/vector_search.h"
#include "sql.h"

namespace chimera {

// A Mongo database is a MariaDB database and a Mongo collection is a table, so
// a namespace is just a qualified table name (D2).
struct Namespace {
  std::string db;
  std::string collection;

  std::string table() const;  // `db`.`coll`, ready to paste into SQL
  std::string text() const;   // db.coll, as the wire protocol spells it
};

// Rejects anything that could not be a MariaDB identifier, so a namespace is
// safe to interpolate once it exists.
Namespace parse_namespace(std::string db, std::string collection);

struct UpdateOutcome {
  uint64_t matched = 0;
  uint64_t modified = 0;
  bool upserted = false;
  Value upserted_id;
};

struct IndexSpec {
  std::string name;
  std::vector<std::pair<std::string, int>> keys;  // path, 1 | -1
  bool unique = false;
};

// One collection table, and every operation that touches it. Reads pull the
// filter down into SQL; ordering, projection and paging happen above this layer
// because they need BSON semantics MariaDB's JSON functions cannot express.
class Collection {
public:
  Collection(SqlSession& sql, Namespace ns);

  // Creates chimera_meta if it is missing. Cheap enough to call per command.
  static void bootstrap(SqlSession& sql);

  bool exists() const;
  // Check the caller's CREATE grant and prepare any missing database in the
  // actual missing-table branch. Database creation must use the caller's
  // restricted identity; this adapter never creates a user schema itself.
  void create(bool error_if_exists, const std::function<void()>& prepare_create);
  void drop();

  Value insert(const bson_t* document);
  std::vector<Bson> load(const bson_t* filter) const;
  // Read one stable snapshot, keeping only a page of SQL rows in memory.
  void scan_documents(const std::function<void(Bson)>& consume) const;
  uint64_t count(const bson_t* filter) const;
  UpdateOutcome update(const bson_t* filter, const bson_t* update, bool multi, bool upsert);
  uint64_t remove(const bson_t* filter, bool just_one);

  void create_index(const IndexSpec& spec);
  std::vector<IndexSpec> list_indexes() const;
  bool drop_index(const std::string& name);

  // Search definitions describe how to score a path. There is no second
  // copy of the vectors or physical MariaDB index to maintain.
  std::string create_vector_index(const VectorIndex& index);
  std::optional<VectorIndex> vector_index(const std::string& name) const;
  bool drop_vector_index(const std::string& name);

  const Namespace& ns() const { return ns_; }

private:
  std::string where(const bson_t* filter) const;
  void require_exists() const;
  std::unique_ptr<SqlSession::TableLock> lock_data(bool writing = false,
                                                  bool for_scan = false) const;
  void replace_document(const std::string& encoded_id, const bson_t* document);

  SqlSession& sql_;
  Namespace ns_;
};

std::vector<std::string> list_databases(SqlSession& sql);
std::vector<std::string> list_collections(SqlSession& sql, const std::string& db);
void drop_database(SqlSession& sql, const std::string& db);

}  // namespace chimera
