#include <doctest/doctest.h>

#include <string>

#include "chimera/codec.h"
#include "chimera/error.h"
#include "chimera/project.h"
#include "chimera/vector_command.h"

using namespace chimera;

namespace {

VectorQuery query_from(const std::string& json) {
  return parse_vector_query(Value::from_document(from_extjson(json).get()).get());
}

VectorIndex index_from(const std::string& indexes) {
  return parse_vector_index(from_extjson("{\"indexes\":" + indexes + "}").get());
}

}  // namespace

TEST_CASE("one named vector definition can describe a nested path") {
  const std::string definition = R"({"fields":[{"type":"vector","path":"meta.v",
      "numDimensions":2,"similarity":"cosine"}]})";
  const std::string index = R"({"type":"vectorSearch","definition":)" + definition + "}";
  const auto parsed = index_from("[" + index + "]");
  CHECK(parsed.name == "default");
  CHECK(parsed.path == "meta.v");
  CHECK(parsed.dimensions == 2);
  CHECK(parsed.similarity == "cosine");
  CHECK_THROWS_AS(index_from("[" + index + "," + index + "]"), TranslatorError);
  CHECK_THROWS_AS(index_from(R"([{"type":"vectorSearch","definition":{"fields":[]}}])"),
                  TranslatorError);
  CHECK_THROWS_AS(index_from(R"([{"type":"vectorSearch","definition":{"fields":[
      {"type":"vector","path":"v","numDimensions":2,"similarity":"cosine","quantization":"binary"}
  ]}}])"), TranslatorError);
  CHECK_THROWS_AS(index_from(R"([{"type":"vectorSearch","name":"","definition":)" +
                             definition + "}]"), TranslatorError);
}

TEST_CASE("vector queries require exact mode, an array and a positive integral limit") {
  const std::string base = R"({"index":"v","path":"embedding","queryVector":[1,2],)";
  auto parsed = query_from(base + R"("exact":true,"limit":2.0})");
  CHECK(parsed.index == "v");
  CHECK(parsed.path == "embedding");
  CHECK(parsed.limit == 2);
  CHECK(array_values(parsed.query_vector.get()).size() == 2);
  for (const auto* options : {R"("limit":1)", R"("limit":1,"exact":false)",
                              R"("limit":1,"exact":1)", R"("exact":true,"limit":1.1)",
                              R"("exact":true,"limit":-1)", R"("exact":true,"limit":2147483648)",
                              R"("exact":true,"limit":1,"filter":{})",
                              R"("exact":true,"limit":1,"numCandidates":10)"}) {
    CHECK_THROWS_AS(query_from(base + options + "}"), TranslatorError);
  }
  Bson raw = from_extjson(base + R"("exact":true,"limit":1})");
  BSON_APPEND_INT32(raw.get(), "limit", 2);
  CHECK_THROWS_AS(parse_vector_query(Value::from_document(raw.get()).get()), TranslatorError);
  CHECK_THROWS_AS(parse_vector_query(Value::from_int64(3).get()), TranslatorError);
}

TEST_CASE("vector score projection cannot leak or overwrite the stored document") {
  Bson document = from_extjson(R"({"_id":"a","title":"A","score":99,"v":[1,0]})");
  Bson spec = from_extjson(R"({"_id":0,"title":1,"score":{"$meta":"vectorSearchScore"}})");
  auto out = project(document.get(), spec.get(), 0.0);
  CHECK(bson_count_keys(out.get()) == 2);
  CHECK(path_get(out.get(), {"title"}).has_value());
  CHECK(value_as_double(path_get(out.get(), {"score"})->get()) == 0);
  CHECK(value_as_double(path_get(document.get(), {"score"})->get()) == 99);
  CHECK_THROWS_AS(project(document.get(), spec.get()), TranslatorError);
  auto ids = project(document.get(), from_extjson(R"({"_id":1})").get(), 0.35);
  CHECK(bson_count_keys(ids.get()) == 1);
  CHECK(bson_has_field(ids.get(), "_id"));
  Bson mixed = from_extjson(R"({"title":0,"score":{"$meta":"vectorSearchScore"}})");
  CHECK_THROWS_AS(project(document.get(), mixed.get(), 0.5), TranslatorError);
}
