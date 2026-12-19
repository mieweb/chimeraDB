#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "chimera/bson.h"

namespace chimera {

struct VectorIndex {
  std::string name;
  std::string path;
  int32_t dimensions;
  std::string similarity;
};

// The command layer owns name and namespace validation.
void validate_vector_index(const VectorIndex& index);

struct VectorHit {
  Bson document;
  double score;
};

// Feed a collection snapshot one document at a time. The heap retains at
// most limit documents, with the worst retained match at its root.
class ExactVectorSearch {
public:
  ExactVectorSearch(const VectorIndex& index, const bson_value_t& query_vector, int64_t limit);
  void consider(Bson document);
  std::vector<VectorHit> finish();

private:
  struct Candidate {
    VectorHit hit;
    std::string id;
  };
  static bool better(const Candidate& a, const Candidate& b);

  Path path_;
  std::string similarity_;
  size_t limit_;
  std::vector<double> query_;
  std::vector<double> candidate_;
  std::vector<Candidate> heap_;
};

}  // namespace chimera
