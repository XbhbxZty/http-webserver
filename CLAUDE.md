# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Build

```bash
# Linux (configure under build/)
cd build && cmake .. && make -j$(nproc)

# Windows cross-compile (configure under build-win/)
cd build-win && cmake .. && make -j$(nproc)

# Runtime (run from project root)
./build/simple_server -p 8080
```

Binary name: `simple_server`. The `-p` flag sets the port (default 80).

## Dependencies

- **Muduo** — event-driven networking library (core dependency; provides TcpServer, EventLoop, Buffer, logging)
- **OpenSSL** — HTTPS/SSL support (`ssl`, `crypto`)
- **MySQL Connector/C++** (`mysqlcppconn`) + **MySQL client** (`mysqlclient`) — database connectivity
- **hiredis** (optional) — Redis client; falls back to in-memory session storage if not found. When present, `HTTP_SERVER_HAS_HIREDIS` is defined at compile time

## Architecture

The project is split into two layers:

### HttpServer framework (`HttpServer/`)

The reusable HTTP framework. All classes live under the `http` namespace (sub-namespaces: `http::router`, `http::middleware`, `http::session`, `http::db`, `ssl`).

**Request lifecycle:**
1. `HttpServer::onConnection` — accepts TCP connection (optionally wraps in `ssl::SslConnection` if `useSSL_` is true)
2. `HttpServer::onMessage` — feeds raw bytes to `HttpContext::parseRequest()`, which drives a state machine (`kExpectRequestLine → kExpectHeaders → kExpectBody → kGotAll`)
3. On parse completion, `onRequest` fires → `middlewareChain_.processBefore()` runs all middleware `before()` hooks
4. `handleRequest` tries `router_.route()` first; if no route matches, falls back to `httpCallback_`; if that's unset, returns 404
5. `middlewareChain_.processAfter()` runs all middleware `after()` hooks
6. Response is serialized via `HttpResponse::appendToBuffer()` and sent back

**Key modules:**

| Module | Key files | Purpose |
|--------|-----------|---------|
| HTTP parsing | `HttpContext.h/cpp`, `HttpRequest.h`, `HttpResponse.h/cpp` | Parse raw bytes into structured request; build/serialize response |
| Router | `Router.h/cpp`, `RouterHandler.h` | Static path matching (exact `RouteKey` hash) and dynamic regex routing (`:param` → regex capture groups). Supports both handler objects (`RouterHandler`) and plain callbacks |
| Middleware | `Middleware.h`, `MiddlewareChain.h/cpp`, `CorsMiddleware.h/cpp` | Chain-of-responsibility: `before(HttpRequest&)` + `after(HttpResponse&)`. CORS middleware is the built-in example |
| Session | `SessionManager.h/cpp`, `Session.h/cpp`, `SessionStorage.h/cpp` | Cookie-based sessions with pluggable storage backends (`MemorySessionStorage`, `RedisSessionStorage`, `HybridSessionStorage`). Session ID generated via `std::mt19937` |
| Database | `DbConnectionPool.h/cpp`, `DbConnection.h/cpp`, `MysqlUtil.h`, `RedisClient.h/cpp` | MySQL connection pool (singleton, blocking dequeue with condition variable); Redis client wrapper (PImpl pattern to hide hiredis types) |
| SSL | `SslContext.h/cpp`, `SslConnection.h/cpp`, `SslConfig.h` | OpenSSL wrapper: context init, cert loading, per-connection TLS handshake |
| Utilities | `FileUtil.h`, `JsonUtil.h` | File read helpers, JSON generation |

### GomokuServer example app (`WebApps/GomokuServer/`)

A web-based Gomoku (五子棋) game built on the framework. Demonstrates the full stack: static page serving, session-based login/register, AI game logic, Redis presence tracking, and route/middleware registration.

- **Entry point:** `src/main.cpp` → creates `GomokuServer`, sets 4 threads, calls `start()`
- `GomokuServer` owns an `HttpServer` instance and wires everything together in `initialize()`: Redis → session storage → routes → middleware → static page cache
- Route handlers (under `handlers/`): `EntryHandler`, `LoginHandler`, `RegisterHandler`, `MenuHandler`, `AiGameStartHandler`, `AiGameMoveHandler`, `LogoutHandler`, `GameBackendHandler`
- `AiGame` encapsulates the AI opponent logic (minimax-based decision)
- Redis is used for presence/online-user tracking with automatic recovery and fallback to in-memory mode

## Namespace conventions

- Framework code: `http` (core), `http::router`, `http::middleware`, `http::session`, `http::db`, `ssl`
- App code: global namespace (GomokuServer and its handlers are not namespaced)

## Working rules

- Before modifying code, first explain which files will be changed and why.
- Prefer minimal changes over large refactors.
- Do not change public APIs unless explicitly requested.
- Do not modify build scripts unless the task requires it.
- When analyzing code, provide the call chain and relevant file paths.
- For interview preparation, explain concepts in Chinese and include concise interview-style answers.