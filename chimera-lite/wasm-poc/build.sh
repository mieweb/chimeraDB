#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"

# Refresh the ignored vendor tree so dependency updates take effect on every build.
go mod vendor

# Vitess refers to syscall.SIGHUP, which Go does not define for js/wasm.
vitess_auth=vendor/github.com/dolthub/vitess/go/mysql/auth_server_static.go
sed -i.bak 's/syscall\.SIGHUP/syscall.Signal(0x1)/g' "$vitess_auth"
rm "${vitess_auth}.bak"

GOOS=js GOARCH=wasm go build -mod=vendor -tags gms_pure_go -ldflags="-s -w" -o main.wasm .
install -m 0644 "$(go env GOROOT)/lib/wasm/wasm_exec.js" .
ls -lh main.wasm
