# Kama HTTPServer 项目结构流程图

本文档根据当前代码绘制。项目由可复用的 HTTP 服务框架和基于该框架实现的
在线五子棋应用组成。

## 1. 分层结构图

```mermaid
flowchart TB
    Client["浏览器 / HTTP 客户端<br/>发送 HTTP 请求，接收 HTML 或 JSON 响应"]

    subgraph Framework["HttpServer 通用框架"]
        Muduo["Muduo TcpServer + EventLoop<br/>接收 TCP 连接，驱动非阻塞网络 I/O"]
        SSL["可选 HTTPS 链路<br/>SslContext 加载证书；SslConnection 完成握手和解密"]
        Server["HttpServer<br/>串联连接、消息、请求、路由和响应回调"]
        Context["HttpContext<br/>用状态机从 Buffer 解析请求行、请求头和请求体"]
        Request["HttpRequest<br/>保存方法、路径、查询参数、请求头、请求体和 HTTP 版本"]
        Middleware["MiddlewareChain<br/>按注册顺序执行 before()，按逆序执行 after()"]
        Cors["CorsMiddleware<br/>处理 OPTIONS 预检请求，并追加 CORS 响应头"]
        Router["Router<br/>按 method + path 匹配；支持精确路由和正则动态路由"]
        Response["HttpResponse<br/>保存状态、响应头、响应体和连接策略，并序列化 HTTP 报文"]
    end

    subgraph App["GomokuServer 五子棋应用"]
        Main["main.cpp<br/>读取 -p 端口，创建 GomokuServer，配置 4 个工作线程并启动服务"]
        Gomoku["GomokuServer<br/>应用装配入口：初始化数据库、Redis、Session、缓存、中间件和路由"]

        subgraph Handlers["路由处理器"]
            PageHandlers["页面处理器<br/>EntryHandler、MenuHandler、GameBackendHandler 返回缓存 HTML"]
            AuthHandlers["账号处理器<br/>RegisterHandler、LoginHandler、LogoutHandler 管理用户和登录状态"]
            GameHandlers["AI 对局处理器<br/>AiGameStartHandler、AiGameMoveHandler、restart 回调管理用户棋局"]
            BackendHandler["后台数据回调<br/>返回当前在线数、历史峰值和注册用户总数"]
        end

        StaticCache["静态页面缓存<br/>将入口、菜单、后台、AI 对局和 404 HTML 文件加载到内存"]
        AiGame["AiGame<br/>维护 15x15 棋盘，校验落子，判断胜负，并计算 AI 落子"]
        Presence["在线状态表<br/>在内存记录用户 Session ID；Redis 未同步时标记 dirty"]
        Recovery["Redis 恢复定时器<br/>每 5 秒尝试重连，回放待同步 Session 操作并同步在线状态"]
    end

    subgraph Storage["存储与外部服务"]
        SessionManager["SessionManager<br/>读取 sessionId Cookie，创建或加载 Session，刷新 TTL，并写入 Set-Cookie"]
        HybridSession["HybridSessionStorage<br/>始终写内存；Redis 健康时同步写入；失败时缓存带版本号的待同步操作"]
        MemorySession["MemorySessionStorage<br/>Redis 不可用时维持 Session 可用性的进程内降级存储"]
        RedisSession["RedisSessionStorage + RedisClient<br/>通过 hiredis 持久化 Session 数据和带 TTL 的在线用户键"]
        Redis[("Redis<br/>可选的 Session 与在线状态外部存储")]
        MysqlUtil["MysqlUtil<br/>供 Handler 和 GomokuServer 执行 SQL 查询与更新的便捷封装"]
        DbPool["DbConnectionPool<br/>复用 MySQL 连接，并定期检查连接健康状态"]
        MySQL[("MySQL / Gomoku 数据库<br/>存储注册用户")]
    end

    Main --> Gomoku
    Gomoku --> Server
    Client --> Muduo
    Muduo --> Server
    Server -. "启用 HTTPS 时" .-> SSL
    SSL -. "解密后的字节流" .-> Context
    Server --> Context
    Context --> Request
    Request --> Middleware
    Middleware --> Cors
    Middleware --> Router
    Router --> PageHandlers
    Router --> AuthHandlers
    Router --> GameHandlers
    Router --> BackendHandler
    PageHandlers --> StaticCache
    GameHandlers --> AiGame
    AuthHandlers --> SessionManager
    GameHandlers --> SessionManager
    PageHandlers --> SessionManager
    AuthHandlers --> MysqlUtil
    BackendHandler --> MysqlUtil
    AuthHandlers --> Presence
    GameHandlers --> Presence
    SessionManager --> HybridSession
    HybridSession --> MemorySession
    HybridSession --> RedisSession
    Presence --> RedisSession
    Recovery --> RedisSession
    Recovery --> HybridSession
    Gomoku --> Recovery
    RedisSession --> Redis
    MysqlUtil --> DbPool
    DbPool --> MySQL
    PageHandlers --> Response
    AuthHandlers --> Response
    GameHandlers --> Response
    BackendHandler --> Response
    Cors --> Response
    Response --> Server
    Server --> Muduo
    Muduo --> Client
```

## 2. 单次请求处理流程

```mermaid
sequenceDiagram
    autonumber
    actor Client as 浏览器 / HTTP 客户端
    participant Tcp as Muduo TcpServer
    participant HS as HttpServer
    participant SSL as 可选 SslConnection
    participant HC as HttpContext
    participant MW as MiddlewareChain + CORS
    participant RT as Router
    participant H as 命中的 Handler
    participant SM as SessionManager
    participant ST as 混合 Session 存储
    participant DB as MySQL / Redis / 内存
    participant HR as HttpResponse

    Client->>Tcp: 发送 HTTP 请求字节
    Tcp->>HS: onMessage(conn, buffer, timestamp)
    opt 已启用 HTTPS
        HS->>SSL: 完成握手或解密网络数据
        SSL-->>HS: 返回解密后的 Buffer
    end
    HS->>HC: parseRequest(buffer)
    HC-->>HS: 生成完整 HttpRequest
    HS->>MW: processBefore(mutableRequest)
    alt OPTIONS CORS 预检请求
        MW-->>HS: 抛出已构造的 204 或 403 HttpResponse
    else 普通请求
        MW->>RT: route(method, path)
        RT->>H: 调用命中的对象 Handler 或回调函数
        opt 路由需要登录态
            H->>SM: getSession(request, response)
            SM->>ST: load or save session
            ST->>DB: 优先使用 Redis，同时保留内存降级
            SM-->>H: 返回已刷新 TTL 的 Session
        end
        opt 路由读取或修改应用数据
            H->>DB: 查询 MySQL 用户、更新在线状态或访问 AI 棋局
        end
        H->>HR: 设置状态码、响应头、响应体和连接策略
        H-->>RT: 返回
        RT-->>HS: 路由已处理或未匹配
        HS->>MW: processAfter(response)
    end
    HS->>HR: appendToBuffer()
    HR-->>HS: 序列化后的 HTTP 响应字节
    HS->>Tcp: send(buffer)
    Tcp-->>Client: 返回 HTML 或 JSON 响应
```

## 3. 应用路由分发表

```mermaid
flowchart LR
    Req["Router 输入<br/>HTTP method + 精确路径"] --> Public["公开页面<br/>GET / 和 GET /entry<br/>EntryHandler 返回缓存的 entry.html"]
    Req --> Account["账号 API<br/>POST /register、POST /login、POST /user/logout<br/>RegisterHandler、LoginHandler、LogoutHandler"]
    Req --> Menu["登录后菜单<br/>GET /menu<br/>MenuHandler 校验 Session 并返回缓存的 menu.html"]
    Req --> Game["AI 五子棋<br/>GET /aiBot/start、POST /aiBot/move、GET /aiBot/restart<br/>创建、更新或重置用户的 AiGame"]
    Req --> Backend["监控页面与数据<br/>GET /backend、GET /backend_data<br/>返回后台 HTML 或 JSON 统计信息"]
    Req --> Missing["没有匹配路由<br/>HttpServer 返回 404 Not Found"]
```

## 4. 节点说明

| 节点 | 职责 | 主要实现 |
| --- | --- | --- |
| `main.cpp` | 创建应用服务，设置端口和工作线程数量，进入事件循环。 | `WebApps/GomokuServer/src/main.cpp` |
| `GomokuServer` | 装配完整应用，注册中间件和路由。 | `WebApps/GomokuServer/src/GomokuServer.cpp` |
| `HttpServer` | 管理 Muduo 回调、可选 SSL、报文解析、路由分发和响应发送。 | `HttpServer/src/http/HttpServer.cpp` |
| `HttpContext` | 从网络 Buffer 增量解析 HTTP/1.0 和 HTTP/1.1 请求。 | `HttpServer/src/http/HttpContext.cpp` |
| `HttpRequest` | 表示解析后的请求元数据和内容。 | `HttpServer/src/http/HttpRequest.cpp` |
| `MiddlewareChain` | 提供请求前置处理和响应后置处理扩展点。 | `HttpServer/src/middleware/MiddlewareChain.cpp` |
| `CorsMiddleware` | 短路处理 CORS 预检请求，并追加 CORS 响应头。 | `HttpServer/src/middleware/cors/CorsMiddleware.cpp` |
| `Router` | 将精确或动态路由分发给回调函数或 `RouterHandler` 对象。 | `HttpServer/src/router/Router.cpp` |
| `HttpResponse` | 将响应状态转换为 HTTP 线上传输格式。 | `HttpServer/src/http/HttpResponse.cpp` |
| `SessionManager` | 管理基于 Cookie 的 Session，并委托存储层完成持久化。 | `HttpServer/src/session/SessionManager.cpp` |
| `HybridSessionStorage` | 在内存中保持 Session 可用，并在条件允许时同步到 Redis。 | `HttpServer/src/session/SessionStorage.cpp` |
| `RedisClient` | 封装 hiredis 的 `PING`、`SETEX`、`GET` 和 `DEL` 等操作。 | `HttpServer/src/utils/RedisClient.cpp` |
| `DbConnectionPool` | 复用 MySQL 连接，并执行连接健康检查。 | `HttpServer/src/utils/db/DbConnectionPool.cpp` |
| `AiGame` | 实现人机五子棋的内存棋局模型。 | `WebApps/GomokuServer/src/AiGame.cpp` |
| 静态页面缓存 | 避免每次页面请求都重新读取 HTML 资源文件。 | `WebApps/GomokuServer/src/GomokuServer.cpp` |
| Redis 恢复定时器 | 在临时故障后恢复 Redis 同步。 | `WebApps/GomokuServer/src/GomokuServer.cpp` |

## 5. 运行时说明

- 五子棋应用当前使用默认参数 `useSSL = false` 创建 `HttpServer`。框架已包含 HTTPS
  能力，但应用入口暂未启用。
- Redis 是可选构建依赖。缺少 hiredis 或 Redis 不可用时，Session 仍可通过
  `MemorySessionStorage` 保持可用。
- 应用依赖 MySQL 完成用户注册、登录和注册用户数统计。
- HTML 资源会在 `GomokuServer` 初始化时加载到内存缓存中。
