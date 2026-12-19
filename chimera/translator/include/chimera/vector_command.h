#pragma once

#include "chimera/vector_search.h"

namespace chimera {

// The first implementation registers one named vector field per command.
VectorIndex parse_vector_index(const bson_t* command);
std::string parse_drop_search_index(const bson_t* command);

struct VectorQuery {
  std::string index;
  std::string path;
  Value query_vector;
  int32_t limit;
};

VectorQuery parse_vector_query(const bson_value_t& options);

}  // namespace chimera
