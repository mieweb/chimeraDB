"""Live exact search checks. Each run owns a random database on each target."""
import argparse
from array import array
from concurrent.futures import ThreadPoolExecutor
import math
import random
import secrets
import statistics
import subprocess
import threading
import time

from pymongo import MongoClient
from pymongo.errors import OperationFailure


def definition(metric, dimensions):
    field = dict(type="vector", path="v", numDimensions=dimensions, similarity=metric)
    return dict(name=metric, type="vectorSearch", definition={"fields": [field]})


def create_index(coll, metric, dimensions):
    name = coll.create_search_index(definition(metric, dimensions))
    assert name == metric, name


def stage(query, metric="cosine", limit=10):
    return {"$vectorSearch": dict(path="v", exact=True, index=metric, queryVector=query, limit=limit)}


def search(coll, query, metric="cosine", limit=10, *tail):
    return list(coll.aggregate([stage(query, metric, limit),
                                {"$project": {"score": {"$meta": "vectorSearchScore"}}}, *tail]))


def score(metric, a, b):
    # MongoDB uses float32 components. The oracle scores every row and fully
    # sorts the results, independently of the plugin's bounded top-k heap.
    a, b = array("f", a), array("f", b)
    if metric == "euclidean":
        # mongot normalizes the squared distance, e.g. a distance of 2 scores 0.2.
        return 1 / (1 + math.dist(a, b) ** 2)
    dot = math.fsum(x * y for x, y in zip(a, b))
    if metric == "cosine":
        dot /= math.hypot(*a) * math.hypot(*b)
    return max(0, (1 + dot) / 2)


def dataset(count, dimensions, metric="cosine"):
    rng = random.Random(719)

    def vector():
        v = [rng.uniform(-1, 1) for _ in range(dimensions)]
        if metric == "dotProduct":
            norm = math.hypot(*v)
            v = [x / norm for x in v]
        return v

    return vector(), [{"_id": f"d{i:05}", "v": vector()} for i in range(count)]


def prepare_corpus(coll, query, docs, metric, reference):
    coll.insert_many(docs)
    create_index(coll, metric, len(query))
    if not reference:
        return
    # mongot builds asynchronously. Wait for all IDs, including those far from top-k.
    deadline = time.monotonic() + 120
    while True:
        indexes = list(coll.list_search_indexes(metric))
        if indexes and indexes[0].get("queryable"):
            hits = search(coll, query, metric, len(docs))
            if {hit["_id"] for hit in hits} == {doc["_id"] for doc in docs}:
                return
        if time.monotonic() >= deadline:
            raise AssertionError(f"reference index did not catch up: {indexes}")
        time.sleep(0.5)


def check_rankings(db, reference=False):
    for metric in ("cosine", "euclidean", "dotProduct"):
        coll = db[metric]
        query, docs = dataset(321, 16, metric)
        prepare_corpus(coll, query, docs, metric, reference)
        expected = sorted(((doc["_id"], score(metric, query, doc["v"])) for doc in docs),
                          key=lambda pair: (-pair[1], pair[0]))
        assert search(coll, query, "missing") == []
        if metric == "cosine":
            # Compare acceptance/rejection. mongot and ChimeraDB can report
            # different numeric codes for the same invalid query.
            for change in ({"queryVector": query[:-1]}, {"queryVector": [0] * len(query)},
                           {"path": "other"}, {"limit": 0}, {"numCandidates": 100}):
                spec = stage(query, metric)
                spec["$vectorSearch"].update(change)
                rejected(lambda: list(coll.aggregate([spec])), codes=None if reference else (2, 9, 14, 238))
        for k in (1, 10, 115):
            hits = search(coll, query, metric, k)
            assert [hit["_id"] for hit in hits] == [key for key, _ in expected[:k]], (metric, k, hits)
            for hit, (_, target) in zip(hits, expected):
                assert set(hit) == {"_id", "score"}, hit
                assert math.isclose(hit["score"], target, abs_tol=1e-6), (metric, hit, target)
        print(f"  ok  {metric}: 100% recall at k=1,10,115 and scores within 1e-6")
    docs = [{"_id": key, "v": [x, 0]} for key, x in (("a", 2), ("b", 0), ("c", -2))]
    prepare_corpus(db.nonunit, [1, 0], docs, "dotProduct", reference)
    assert search(db.nonunit, [1, 0], "dotProduct") == [
        {"_id": "a", "score": 1.5}, {"_id": "b", "score": 0.5}, {"_id": "c", "score": 0.0}]
    print("  ok  unknown index, invalid queries and non-unit dot products")


def rejected(call, codes=(2, 9, 14, 238, 40414)):
    try:
        call()
    except OperationFailure as error:
        if codes is not None:
            assert error.code in codes, error
        return
    raise AssertionError("invalid vector search request unexpectedly succeeded")


def check_validation(coll):
    for dimensions in (0, 4097, "2"):
        rejected(lambda: create_index(coll, "cosine", dimensions))
    rejected(lambda: create_index(coll, "unknown", 2))
    command = {"createSearchIndexes": coll.name, "indexes": [definition("cosine", 2)]}
    created = coll.database.command(command)["indexesCreated"]
    assert created[0]["id"] and created[0]["name"] == "cosine", created
    assert coll.database.command(command)["indexesCreated"] == created
    rejected(lambda: create_index(coll, "cosine", 3), (85,))
    assert search(coll, [1, 0]) == []
    for changes in ({"queryVector": [1, "bad"]}, {"queryVector": [float("inf"), 1]},
                    {"limit": 1.5}, {"exact": False}, {"filter": {"owner": "abc"}}):
        spec = stage([1, 0])
        spec["$vectorSearch"].update(changes)
        rejected(lambda: list(coll.aggregate([spec])))
    spec = stage([1, 0])
    del spec["$vectorSearch"]["exact"]
    rejected(lambda: list(coll.aggregate([spec])))
    rejected(lambda: list(coll.aggregate([{"$limit": 1}, stage([1, 0])])))
    print("  ok  empty collection, invalid definitions, vectors, stage order and unsupported inputs")


def check_writes(coll, args):
    def ids():
        return [hit["_id"] for hit in search(coll, [1, 0])]

    # Stable string IDs break ties, even when two tied results straddle k.
    coll.insert_many([{"_id": "c", "v": [0, 1]}, {"_id": "b", "v": [1, 0]},
                      {"_id": "a", "v": [1, 0]}, {"_id": "missing"},
                      {"_id": "short", "v": [1]}, {"_id": "bad", "v": ["x", 2]}])
    assert ids() == ["a", "b", "c"]
    assert search(coll, [1, 0], limit=1) == [{"_id": "a", "score": 1.0}]
    assert search(coll, [1, 0], "cosine", 3, {"$skip": 1}, {"$limit": 1}) == [
        {"_id": "b", "score": 1.0}]
    assert list(coll.aggregate([stage([1, 0], limit=1)])) == [{"_id": "a", "v": [1, 0]}]
    coll.update_one({"_id": "a"}, {"$set": {"v": [-1, 0]}})
    assert ids() == ["b", "c", "a"]
    coll.delete_one({"_id": "b"})
    assert ids() == ["c", "a"]

    # The leading byte of a string key is its BSON type. ROW_COUNT makes a
    # no-op mutation fail the rollback test even if the final ranking matches.
    def sql(mutation, end="COMMIT"):
        statement = f"START TRANSACTION; {mutation}; SELECT ROW_COUNT(); {end}"
        rows = subprocess.check_output([args.client, "--no-defaults", "--socket=" + args.socket,
                                        "--user=root", "-NBe", statement], text=True, timeout=15)
        assert rows.strip() == "1", rows

    table = f"`{coll.database.name}`.`{coll.name}`"
    insert = f"""INSERT INTO {table} (_id,doc) VALUES (CONCAT(0x02,'sql'),'{{"_id":"sql","v":[1,0]}}')"""
    sql(insert, "ROLLBACK")
    assert ids() == ["c", "a"]
    sql(insert)
    assert ids() == ["sql", "c", "a"]
    sql(f"UPDATE {table} SET doc=JSON_SET(doc,'$.v',JSON_ARRAY(-1,0)) WHERE _id=CONCAT(0x02,'sql')")
    assert ids() == ["c", "a", "sql"]
    sql(f"DELETE FROM {table} WHERE _id=CONCAT(0x02,'sql')")
    assert ids() == ["c", "a"]
    coll.drop()
    coll.insert_one({"_id": "new", "v": [1, 0]})
    assert ids() == []
    create_index(coll, "cosine", 2)
    assert ids() == ["new"]
    create_index(coll, "euclidean", 2)
    coll.drop_search_index("cosine")
    assert ids() == []
    assert search(coll, [1, 0], "euclidean") == [{"_id": "new", "score": 1.0}]
    create_index(coll, "cosine", 2)
    assert ids() == ["new"]
    print("  ok  ties, projections, wire and SQL mutations, rollback, drop and recreate")


def sample_rss(pid, stop):
    peak = 0
    while True:
        peak = max(peak, int(subprocess.check_output(["ps", "-o", "rss=", "-p", str(pid)])))
        if stop.wait(0.005):
            return peak


def benchmark(db, pid):
    print("  Warm end-to-end latency, k=10. RSS samples cover the whole MariaDB process.")
    for count, dimensions in ((128, 16), (1024, 16), (1024, 128)):
        coll = db[f"bench_{count}_{dimensions}"]
        query, docs = dataset(count, dimensions)
        coll.insert_many(docs)
        create_index(coll, "cosine", dimensions)
        search(coll, query)
        elapsed = []
        stop = threading.Event()
        with ThreadPoolExecutor(max_workers=1) as pool:
            peak = pool.submit(sample_rss, pid, stop)
            try:
                for _ in range(7):
                    start = time.perf_counter()
                    hits = search(coll, query)
                    elapsed.append(1000 * (time.perf_counter() - start))
                    assert len(hits) == 10
            finally:
                stop.set()
        print(f"  n={count} dims={dimensions} median_ms={statistics.median(elapsed):.2f} "
              f"sampled_peak_rss_KiB={peak.result()}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, type=int)
    parser.add_argument("--client", required=True)
    parser.add_argument("--socket", required=True)
    parser.add_argument("--pid", required=True, type=int)
    parser.add_argument("--benchmark", action="store_true")
    parser.add_argument("--reference", help="optional MongoDB URI with mongot enabled")
    args = parser.parse_args()
    name = "vector_test_" + secrets.token_hex(8)
    with MongoClient("127.0.0.1", args.port, directConnection=True, serverSelectionTimeoutMS=3000) as client:
        db = client[name]
        try:
            db.create_collection("items")
            check_validation(db.items)
            check_writes(db.items, args)
            check_rankings(db)
            if args.benchmark:
                benchmark(db, args.pid)
        finally:
            client.drop_database(name)
    if args.reference:
        print("  Checking the same seeded queries against MongoDB with mongot")
        with MongoClient(args.reference, serverSelectionTimeoutMS=5000) as client:
            try:
                check_rankings(client[name], reference=True)
            finally:
                client.drop_database(name)


if __name__ == "__main__":
    main()
