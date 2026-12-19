#include "chimera/vector_search.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <utility>

#include "chimera/error.h"
#include "chimera/id.h"

namespace chimera {
namespace {

Path checked_path(const VectorIndex& index) {
  if (index.dimensions < 1 || index.dimensions > 4096) {
    throw bad_value("numDimensions must be between 1 and 4096");
  }
  if (index.similarity != "cosine" && index.similarity != "dotProduct" &&
      index.similarity != "euclidean") {
    throw bad_value("similarity must be cosine, dotProduct or euclidean");
  }
  if (index.path.size() > 65535 || index.path.find('\0') != std::string::npos) {
    throw bad_value("vector field path cannot contain NUL or exceed 65535 bytes");
  }
  Path path = split_path(index.path);  // also rejects empty members
  for (const auto& member : path) {
    if (member.front() == '$') throw bad_value("vector field names cannot start with '$'");
  }
  return path;
}

// The same checks apply to query and document vectors. Invalid queries are
// errors. Invalid document fields are ineligible, as they would be at indexing.
const char* read_vector(const bson_value_t& value, const std::string& similarity,
                        std::vector<double>& out) {
  if (value.value_type != BSON_TYPE_ARRAY) return "must be an array";
  bson_iter_t it;
  if (!bson_iter_init_from_data(&it, value.value.v_doc.data, value.value.v_doc.data_len)) {
    return "is not a valid array";
  }
  size_t i = 0;
  double squared_length = 0;
  while (bson_iter_next(&it)) {
    if (i == out.size()) return "must have exactly numDimensions elements";
    const char* key = nullptr;
    char buffer[16];
    bson_uint32_to_string(static_cast<uint32_t>(i), &key, buffer, sizeof buffer);
    if (std::strcmp(key, bson_iter_key(&it)) != 0) return "must have consecutive array keys";
    const bson_value_t& component = *bson_iter_value(&it);
    if (!value_is_numeric(component)) return "must contain only numbers";
    const double number = value_as_double(component);
    if (!std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max()) {
      return "must contain finite float32 values";
    }
    // Match float32 embeddings. Double accumulation safely holds the sum
    // of 4096 squared differences even at the extremes of the float32 range.
    const double x = static_cast<float>(number);
    out[i++] = x;
    squared_length += x * x;
  }
  if (i != out.size()) return "must have exactly numDimensions elements";
  if (similarity == "cosine") {
    if (squared_length == 0) return "must have nonzero length for cosine";
    const double length = std::sqrt(squared_length);
    for (double& x : out) x /= length;
  }
  return nullptr;
}

double score(const std::vector<double>& a, const std::vector<double>& b,
             const std::string& similarity) {
  if (similarity == "euclidean") {
    double sum = 0;
    for (size_t i = 0; i < a.size(); ++i) {
      const double delta = a[i] - b[i];
      sum += delta * delta;
    }
    // The mongot reference scores [1,0] against [0,1] as 1/3. It uses
    // squared L2 distance here, even though the docs just say "distance".
    return 1 / (1 + sum);
  }
  // Only cosine is normalized. mongot accepts non-unit inputs to dotProduct
  // and floors negative scores at zero, but allows scores above one.
  const double dot = std::inner_product(a.begin(), a.end(), b.begin(), 0.0);
  const double result = std::max(0.0, (1 + dot) / 2);
  return similarity == "cosine" ? std::min(1.0, result) : result;
}

}  // namespace

void validate_vector_index(const VectorIndex& index) { checked_path(index); }

ExactVectorSearch::ExactVectorSearch(const VectorIndex& index, const bson_value_t& query_vector,
                                     int64_t limit)
    : path_(checked_path(index)), similarity_(index.similarity), limit_(limit),
      query_(index.dimensions), candidate_(index.dimensions) {
  if (limit <= 0) throw bad_value("$vectorSearch limit must be positive");
  // An iterator alone cannot distinguish end of input from a corrupt tail.
  // Check the client array once. Stored BSON comes from the extJSON parser.
  if (query_vector.value_type == BSON_TYPE_ARRAY) {
    bson_t view;
    const auto& data = query_vector.value.v_doc;
    if (!data.data || !bson_init_static(&view, data.data, data.data_len) ||
        !bson_validate(&view, BSON_VALIDATE_NONE, nullptr)) {
      throw bad_value("$vectorSearch queryVector is not a valid BSON array");
    }
  }
  if (const char* problem = read_vector(query_vector, similarity_, query_)) {
    throw bad_value(std::string("$vectorSearch queryVector ") + problem);
  }
}

bool ExactVectorSearch::better(const Candidate& a, const Candidate& b) {
  if (a.hit.score != b.hit.score) return a.hit.score > b.hit.score;
  return a.id < b.id;  // InnoDB primary key order, independent of scan order
}

void ExactVectorSearch::consider(Bson document) {
  auto vector = path_get(document.get(), path_);
  if (!vector || read_vector(vector->get(), similarity_, candidate_)) return;
  const double result = score(query_, candidate_, similarity_);
  if (heap_.size() == limit_ && result < heap_.front().hit.score) return;

  auto id = path_get(document.get(), {"_id"});
  if (!id || (id->type() != BSON_TYPE_OID && id->type() != BSON_TYPE_UTF8 &&
              !value_is_numeric(id->get()))) {
    return;
  }
  Candidate next{{std::move(document), result}, encode_id(id->get())};
  if (heap_.size() == limit_) {
    if (!better(next, heap_.front())) return;
    std::pop_heap(heap_.begin(), heap_.end(), better);
    heap_.pop_back();
  }
  heap_.push_back(std::move(next));
  std::push_heap(heap_.begin(), heap_.end(), better);
}

std::vector<VectorHit> ExactVectorSearch::finish() {
  std::sort_heap(heap_.begin(), heap_.end(), better);
  std::vector<VectorHit> hits;
  hits.reserve(heap_.size());
  for (auto& candidate : heap_) hits.push_back(std::move(candidate.hit));
  heap_.clear();
  return hits;
}

}  // namespace chimera
