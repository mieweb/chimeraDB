#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>
#include <string>
#include <utility>

#include "chimera/codec.h"
#include "chimera/error.h"
#include "chimera/vector_search.h"

using namespace chimera;

namespace {

Value query(const std::string& json) {
  Bson holder = from_extjson("{\"q\":" + json + "}");
  return path_get(holder.get(), {"q"}).value();
}

int id(const VectorHit& hit) {
  return path_get(hit.document.get(), {"_id"}).value().get().value.v_int32;
}

}  // namespace

TEST_CASE("vector definitions validate the path, dimensions and metric") {
  VectorIndex index{"books", "meta.embedding", 4096, "cosine"};
  CHECK_NOTHROW(validate_vector_index(index));
  index.dimensions = 1;
  CHECK_NOTHROW(validate_vector_index(index));
  for (const int dimensions : {-100, 0, 4097}) {
    index.dimensions = dimensions;
    CHECK_THROWS_AS(validate_vector_index(index), TranslatorError);
  }
  index.dimensions = 2;
  index.similarity = "manhattan";
  CHECK_THROWS_AS(validate_vector_index(index), TranslatorError);
  index.similarity = "dotProduct";
  for (const auto& path : std::vector<std::string>{"", ".v", "v.", "x..v", "$v", "x.$v",
                                                   std::string("a\0b", 3), std::string(65536, 'a')}) {
    index.path = path;
    CHECK_THROWS_AS(validate_vector_index(index), TranslatorError);
  }
}

TEST_CASE("exact search validates queries even when the collection is empty") {
  VectorIndex index{"idx", "v", 2, "cosine"};
  for (const auto* invalid : {"null", "2", "{}", "[]", "[1]", "[1,2,3]", "[1,true]",
                              R"([1,"2"])", "[0,0]", "[[1],1]", "[1,1e80]"}) {
    CHECK_THROWS_AS(ExactVectorSearch(index, query(invalid).get(), 2), TranslatorError);
  }
  for (double x : {std::numeric_limits<double>::infinity(),
                   -std::numeric_limits<double>::infinity(),
                   std::numeric_limits<double>::quiet_NaN()}) {
    auto a = make_array({Value::from_double(x), Value::from_int64(1)});
    CHECK_THROWS_AS(ExactVectorSearch(index, Value::from_array(a.get()).get(), 2), TranslatorError);
  }
  const auto q = query("[1,0]");
  Bson malformed = from_extjson(R"({"0":1,"2":0})");
  CHECK_THROWS_AS(ExactVectorSearch(index, Value::from_array(malformed.get()).get(), 2),
                  TranslatorError);
  CHECK_THROWS_AS(ExactVectorSearch(index, q.get(), 0), TranslatorError);
  CHECK_THROWS_AS(ExactVectorSearch(index, q.get(), -1), TranslatorError);
  CHECK(ExactVectorSearch(index, q.get(), 2).finish().empty());
}

TEST_CASE("cosine searches nested vectors and skips ineligible stored rows") {
  ExactVectorSearch search({"index", "meta.v", 2, "cosine"}, query("[2,0]").get(), 10);
  for (const auto* invalid : {R"({"_id":0})", R"({"meta":{"v":[1,0]}})",
                              R"({"_id":{},"meta":{"v":[1,0]}})", R"({"_id":1,"meta":{"v":3}})",
                              R"({"_id":2,"meta":{"v":[1]}})", R"({"_id":3,"meta":{"v":[0,0]}})",
                              R"({"_id":4,"meta":{"v":[1,"x"]}})",
                              R"({"_id":5,"meta":{"v":[1,{"$numberDouble":"NaN"}]}})"}) {
    search.consider(from_extjson(invalid));
  }
  search.consider(from_extjson(R"({"_id":6,"meta":{"v":[-3,0]}})"));
  search.consider(from_extjson(R"({"_id":7,"meta":{"v":[0,42]}})"));
  search.consider(from_extjson(R"({"_id":8,"meta":{"v":[{"$numberLong":"3"},4.0]}})"));
  search.consider(from_extjson(R"({"_id":9,"meta":{"v":[20,0]},"title":"retained"})"));
  auto hits = search.finish();
  REQUIRE(hits.size() == 4);
  CHECK(id(hits[0]) == 9);
  CHECK(path_get(hits[0].document.get(), {"title"}).has_value());
  CHECK(hits[0].score == 1);
  CHECK(hits[1].score == doctest::Approx(0.8));
  CHECK(hits[2].score == 0.5);
  CHECK(hits[3].score == 0);
}

TEST_CASE("dotProduct matches mongot for zero and non-unit vectors, including scores above one") {
  const VectorIndex index{"idx", "v", 2, "dotProduct"};
  ExactVectorSearch search(index, query("[2,0]").get(), 5);
  search.consider(from_extjson(R"({"_id":1,"v":[3,4]})"));
  search.consider(from_extjson(R"({"_id":2,"v":[-1,0]})"));
  search.consider(from_extjson(R"({"_id":3,"v":[1,0]})"));
  search.consider(from_extjson(R"({"_id":4,"v":[0,0]})"));
  search.consider(from_extjson(R"({"_id":5,"v":[2,0]})"));
  auto hits = search.finish();
  REQUIRE(hits.size() == 5);
  CHECK(hits[0].score == 3.5);
  CHECK(hits[1].score == 2.5);
  CHECK(hits[2].score == 1.5);
  CHECK(hits[3].score == 0.5);
  CHECK(hits[4].score == 0);
}

TEST_CASE("euclidean scores use squared distance and permit zero and extreme float32 vectors") {
  ExactVectorSearch search({"idx", "v", 2, "euclidean"}, query("[0,0]").get(), 5);
  search.consider(from_extjson(R"({"_id":1,"v":[3,4]})"));
  search.consider(from_extjson(R"({"_id":2,"v":[0,0]})"));
  search.consider(from_extjson(R"({"_id":3,"v":[3e38,-3e38]})"));
  search.consider(from_extjson(R"({"_id":4,"v":[3e39,-3e39]})"));
  auto hits = search.finish();
  REQUIRE(hits.size() == 3);
  CHECK(hits[0].score == 1);
  CHECK(hits[1].score == doctest::Approx(1.0 / 26));
  CHECK(hits[2].score > 0);
  CHECK(hits[2].score < 1e-76);
}

TEST_CASE("ties at the cutoff use the encoded primary key in any scan order") {
  const VectorIndex index{"idx", "v", 1, "euclidean"};
  for (bool reverse : {true, false}) {
    ExactVectorSearch search(index, query("[0]").get(), 2);
    std::vector<int> ids{2, 100, -10, 5};
    if (reverse) std::reverse(ids.begin(), ids.end());
    for (int n : ids) {
      search.consider(from_extjson("{\"_id\":" + std::to_string(n) + ",\"v\":[1]}"));
    }
    auto hits = search.finish();
    REQUIRE(hits.size() == 2);
    CHECK(id(hits[0]) == -10);
    CHECK(id(hits[1]) == 2);
  }
}

TEST_CASE("tied matches preserve all supported primary key types") {
  ExactVectorSearch search({"idx", "v", 1, "euclidean"}, query("[0]").get(), 5);
  for (const auto* doc : {R"({"_id":2,"v":[0]})", R"({"_id":{"$numberLong":"-1"},"v":[0]})",
                          R"({"_id":{"$oid":"0123456789abcdef01234567"},"v":[0]})",
                          R"({"_id":"a","v":[0]})", R"({"_id":0.5,"v":[0]})"}) {
    search.consider(from_extjson(doc));
  }
  auto hits = search.finish();
  REQUIRE(hits.size() == 5);
  const bson_type_t types[] = {BSON_TYPE_DOUBLE, BSON_TYPE_UTF8, BSON_TYPE_OID,
                               BSON_TYPE_INT64, BSON_TYPE_INT32};
  for (size_t i = 0; i < hits.size(); ++i) {
    CHECK(path_get(hits[i].document.get(), {"_id"}).value().type() == types[i]);
  }
}

TEST_CASE("the maximum dimension works with canonical array keys and float32 rounding") {
  std::vector<Value> coordinates(4096, Value::from_int64(0));
  coordinates.back() = Value::from_double(16777217.0);
  auto q = Value::from_array(make_array(coordinates).get());
  ExactVectorSearch search({"idx", "v", 4096, "euclidean"}, q.get(), 1);
  coordinates.back() = Value::from_double(16777216.0);
  auto doc = from_extjson(R"({"_id":1})");
  auto v = Value::from_array(make_array(coordinates).get());
  search.consider(path_set(doc.get(), {"v"}, v.get()));
  auto hits = search.finish();
  REQUIRE(hits.size() == 1);
  CHECK(hits[0].score == 1);
}

TEST_CASE("the heap matches an independent exhaustive ranking on seeded data") {
  std::mt19937 rng(167);
  std::vector<std::pair<double, int>> reference;
  ExactVectorSearch search({"idx", "v", 2, "euclidean"}, query("[5,-4]").get(), 11);
  for (int n = 0; n < 500; ++n) {
    const int x = static_cast<int>(rng() % 101) - 50;
    const int y = static_cast<int>(rng() % 101) - 50;
    reference.emplace_back(std::hypot(x - 5, y + 4), n);
    search.consider(from_extjson("{\"_id\":" + std::to_string(n) + ",\"v\":[" +
                                 std::to_string(x) + "," + std::to_string(y) + "]}"));
  }
  std::sort(reference.begin(), reference.end());
  auto hits = search.finish();
  REQUIRE(hits.size() == 11);
  for (size_t i = 0; i < hits.size(); ++i) {
    CHECK(id(hits[i]) == reference[i].second);
    const double distance = reference[i].first;
    CHECK(hits[i].score == doctest::Approx(1 / (1 + distance * distance)).epsilon(1e-12));
  }
}
