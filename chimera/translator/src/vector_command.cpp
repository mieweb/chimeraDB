#include "chimera/vector_command.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <set>
#include <string_view>

#include "chimera/error.h"

namespace chimera {
namespace {

// Allow only the options whose semantics we actually implement. In particular
// an ignored filter would silently change which documents can win a search.
void check_fields(const bson_t* doc, std::initializer_list<std::string_view> supported) {
  std::set<std::string_view> seen;
  bson_iter_t it;
  if (!bson_iter_init(&it, doc)) throw failed_to_parse("invalid vector search document");
  while (bson_iter_next(&it)) {
    const std::string_view key(bson_iter_key(&it));
    if (!seen.insert(key).second)
      throw failed_to_parse("duplicate vector search field: " + std::string(key));
    if (std::find(supported.begin(), supported.end(), key) == supported.end())
      throw not_implemented("unsupported vector search option: " + std::string(key));
  }
}

bson_iter_t required(const bson_t* doc, const char* key) {
  bson_iter_t it;
  if (!bson_iter_init_find(&it, doc, key))
    throw missing_command_field(std::string("vector search requires '") + key + "'");
  return it;
}

std::string text(const bson_t* doc, const char* key) {
  auto it = required(doc, key);
  if (!BSON_ITER_HOLDS_UTF8(&it)) throw type_mismatch(std::string(key) + " must be a string");
  uint32_t size;
  const char* value = bson_iter_utf8(&it, &size);
  if (!size || !bson_utf8_validate(value, size, false))
    throw bad_value(std::string(key) + " must be nonempty UTF-8 without NUL");
  return std::string(value, size);
}

std::string index_name(const bson_t* doc, const char* key) {
  auto name = text(doc, key);
  if (name.size() > 128) throw bad_value("vector index name exceeds 128 bytes");
  return name;
}

int32_t positive_integer(const bson_t* doc, const char* key) {
  auto it = required(doc, key);
  const auto& value = *bson_iter_value(&it);
  if (!value_is_numeric(value)) throw type_mismatch(std::string(key) + " must be numeric");
  const double n = value_as_double(value);
  if (!(n > 0 && n <= std::numeric_limits<int32_t>::max() && std::trunc(n) == n))
    throw bad_value(std::string(key) + " must be a positive 32-bit integer");
  return static_cast<int32_t>(n);
}

// All views reference bytes in the command, whose lifetime spans parsing.
bson_t as_document(const bson_value_t& value, const char* key) {
  bson_t view;
  if (value.value_type != BSON_TYPE_DOCUMENT ||
      !bson_init_static(&view, value.value.v_doc.data, value.value.v_doc.data_len))
    throw type_mismatch(std::string(key) + " must be a document");
  return view;
}

bson_t single_entry(const bson_t* doc, const char* key) {
  auto it = required(doc, key);
  bson_iter_t child;
  if (!BSON_ITER_HOLDS_ARRAY(&it) || !bson_iter_recurse(&it, &child))
    throw type_mismatch(std::string(key) + " must be an array");
  if (!bson_iter_next(&child) || std::string_view(bson_iter_key(&child)) != "0")
    throw failed_to_parse(std::string(key) + " requires one entry");
  auto entry = as_document(*bson_iter_value(&child), key);
  if (bson_iter_next(&child))
    throw not_implemented(std::string(key) + " supports only one entry");
  return entry;
}

}  // namespace

VectorIndex parse_vector_index(const bson_t* command) {
  auto spec = single_entry(command, "indexes");
  check_fields(&spec, {"name", "type", "definition"});
  if (text(&spec, "type") != "vectorSearch")
    throw not_implemented("only vectorSearch indexes are supported");
  auto definition_it = required(&spec, "definition");
  auto definition = as_document(*bson_iter_value(&definition_it), "definition");
  check_fields(&definition, {"fields"});
  auto field = single_entry(&definition, "fields");
  check_fields(&field, {"type", "path", "numDimensions", "similarity"});
  if (text(&field, "type") != "vector")
    throw not_implemented("only vector fields are supported");
  VectorIndex index{bson_has_field(&spec, "name") ? index_name(&spec, "name") : "default",
                    text(&field, "path"), positive_integer(&field, "numDimensions"),
                    text(&field, "similarity")};
  validate_vector_index(index);
  return index;
}

std::string parse_drop_search_index(const bson_t* command) {
  if (bson_has_field(command, "id"))
    throw not_implemented("dropSearchIndex requires a name instead of an id");
  return index_name(command, "name");
}

VectorQuery parse_vector_query(const bson_value_t& options) {
  auto doc = as_document(options, "$vectorSearch");
  check_fields(&doc, {"index", "path", "exact", "limit", "queryVector"});
  auto exact = required(&doc, "exact");
  if (!BSON_ITER_HOLDS_BOOL(&exact)) throw type_mismatch("exact must be a boolean");
  if (!bson_iter_bool(&exact)) throw not_implemented("$vectorSearch requires exact: true");
  auto query = required(&doc, "queryVector");
  if (!BSON_ITER_HOLDS_ARRAY(&query)) throw type_mismatch("queryVector must be an array");
  return {index_name(&doc, "index"), text(&doc, "path"), Value(*bson_iter_value(&query)),
          positive_integer(&doc, "limit")};
}

}  // namespace chimera
