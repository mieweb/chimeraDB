# chimera-lite

Exploration of an embeddable "chimera at the edge" (mobile / browser) — rationale,
findings, and open questions live in [../mobile_idea.md](../mobile_idea.md).

- `wasm-poc/` — go-mysql-server compiled to `js/wasm`: an interactive SQL REPL in the
  browser (↑/↓ history kept across reloads) with `todos` persisted to OPFS.
  From this directory, run `./wasm-poc/serve.sh` to build and serve it on
  http://localhost:8765. To run the same checks as CI:

```sh
cd wasm-poc
go run -mod=readonly -tags gms_pure_go ./nativecheck
./build.sh
```

![The wasm PoC running at http://localhost:8765: a SQL REPL in the browser showing an
UPDATE with JSON_SET and a SELECT COUNT(*) against the OPFS-backed `todos` table](browser.png)
