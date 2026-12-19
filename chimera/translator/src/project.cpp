#include "chimera/project.h"

#include <string>
#include <string_view>
#include <vector>

#include "chimera/error.h"

namespace chimera {
namespace {

bool is_truthy(const bson_value_t& v) {
  switch (v.value_type) {
    case BSON_TYPE_BOOL: return v.value.v_bool;
    case BSON_TYPE_INT32:
    case BSON_TYPE_INT64:
    case BSON_TYPE_DOUBLE: return value_as_double(v) != 0;
    default:
      throw not_implemented("only inclusion/exclusion projections are supported");
  }
}

bool is_vector_score(const bson_value_t& v) {
  if (v.value_type != BSON_TYPE_DOCUMENT) return false;
  bson_t expression;
  bson_iter_t it;
  if (!bson_init_static(&expression, v.value.v_doc.data, v.value.v_doc.data_len) ||
      bson_count_keys(&expression) != 1 || !bson_iter_init_find(&it, &expression, "$meta") ||
      !BSON_ITER_HOLDS_UTF8(&it)) return false;
  uint32_t length = 0;
  const char* name = bson_iter_utf8(&it, &length);
  return std::string_view(name, length) == "vectorSearchScore";
}

}  // namespace

Bson project(const bson_t* document, const bson_t* spec, std::optional<double> vector_score) {
  if (spec == nullptr || bson_count_keys(spec) == 0) return Bson::copy_of(document);

  struct Inclusion {
    Path path;
    bool score;
  };
  std::vector<Inclusion> included;
  std::vector<Path> excluded;
  bool id_excluded = false;

  for (const auto& [name, value] : document_fields(spec)) {
    if (is_vector_score(value.get())) {
      if (!vector_score) throw bad_value("vectorSearchScore requires a preceding $vectorSearch");
      if (name.empty() || name[0] == '$' || name == "_id" || name.find('.') != std::string::npos)
        throw bad_value("vectorSearchScore requires a top-level output field other than _id");
      included.push_back({{name}, true});
      continue;
    }
    const bool keep = is_truthy(value.get());
    if (name == "_id") {
      id_excluded = !keep;
      continue;
    }
    if (keep) included.push_back({split_path(name), false});
    else excluded.push_back(split_path(name));
  }

  if (!included.empty() && !excluded.empty()) {
    throw failed_to_parse("a projection cannot mix inclusion and exclusion");
  }

  Bson out;
  if (included.empty() && (id_excluded || !excluded.empty())) {
    // Exclusion: start from the whole document and remove.
    out = Bson::copy_of(document);
    for (const auto& path : excluded) out = path_unset(out.get(), path);
    if (id_excluded) out = path_unset(out.get(), {"_id"});
    return out;
  }

  // Inclusion: _id comes along unless it was explicitly switched off, and it
  // leads the document so the output field order matches what drivers expect.
  if (!id_excluded) {
    if (auto id = path_get(document, {"_id"})) {
      bson_append_value(out.get(), "_id", 3, &id->get());
    }
  }
  for (const auto& [path, score] : included) {
    if (score) {
      out = path_set(out.get(), path, Value::from_double(*vector_score).get());
    } else if (auto value = path_get(document, path)) {
      out = path_set(out.get(), path, value->get());
    }
  }
  return out;
}

}  // namespace chimera
