# 数据库模块逐层解析

## 整体分层视角

在开始之前，先建立一个直觉：**写代码和盖房子一样，是从地基开始一层一层往上盖的**。你不会先盖屋顶再挖地基。这个项目的数据库模块也遵循同样的思路——从最底层、最基础的东西开始，逐步向外扩展到业务层。

整个模块的层次结构如下：

```
┌──────────────────────────────────────────────┐
│  业务处理器 (LoginHandler, RegisterHandler)    │  ← 使用层
├──────────────────────────────────────────────┤
│  MysqlUtil (便捷工具)                          │  ← 门面层
├──────────────────────────────────────────────┤
│  DbConnectionPool (连接池)                     │  ← 管理层
├──────────────────────────────────────────────┤
│  DbConnection (单条连接)                       │  ← 基础层
├──────────────────────────────────────────────┤
│  DbException (异常类型)                        │  ← 基础设施
└──────────────────────────────────────────────┘
```

下面我们逐层来看。

---

## 第一层：`DbException` — 自定义异常

**文件**: `HttpServer/include/utils/db/DbException.h`

```cpp
class DbException : public std::runtime_error
{
public:
    explicit DbException(const std::string& message)
        : std::runtime_error(message) {}
    explicit DbException(const char* message)
        : std::runtime_error(message) {}
};
```

### 为什么这是第一步？

你可能会觉得："这有什么好写的？直接 `throw std::runtime_error("xxx")` 不就行了吗？"

**一个新手最容易忽略的事实是：代码不只是写给机器看的，也是写给未来的人（包括三个月后的你自己）看的。**

当你看到 `throw std::runtime_error("xxx")` 时，你不知道这是个数据库错误、网络错误、还是业务逻辑错误。但当你看到 `throw DbException("xxx")` 时，你立刻就知道：这是数据库层面的问题。

这个设计还有一个实际好处：**调用方可以只捕获 `DbException`**，而不用捕获所有 `std::runtime_error`：

```cpp
try {
    // 数据库操作
} catch (const DbException& e) {
    // 只处理数据库错误，不影响其他异常
}
```

### 设计要点

- 继承自 `std::runtime_error`，保持和 C++ 标准异常体系的兼容性
- 构造函数用 `explicit`，防止隐式类型转换（这是 C++ 的最佳实践）
- 代码非常短——**好的基础组件通常都很短，它不需要做很多事，只需要清晰地表达一个概念**

---

## 第二层：`DbConnection` — 单条数据库连接

**文件**: `HttpServer/include/utils/db/DbConnection.h` 和 `HttpServer/src/utils/db/DbConnection.cpp`

### 2.1 设计动机

现在我们有了异常类型，下一步是什么？你需要一个东西来**代表一条到 MySQL 服务器的 TCP 连接**。这就是 `DbConnection` 的全部职责——它不管理多条连接，不关心连接池，不关心业务逻辑。它只做一件事：包装一条 MySQL 连接。

**这是面向对象设计中最核心的原则之一：单一职责。一个类只做一件事，把它做好。**

### 2.2 构造函数：建立连接时发生了什么

```cpp
DbConnection::DbConnection(const std::string& host,
                           const std::string& user,
                           const std::string& password,
                           const std::string& database)
    : host_(host), user_(user), password_(password), database_(database)
{
    try {
        // 1. 获取 MySQL 驱动实例
        sql::mysql::MySQL_Driver* driver = sql::mysql::get_mysql_driver_instance();

        // 2. 用驱动建立底层 TCP 连接
        conn_.reset(driver->connect(host_, user_, password_));

        // 3. 选择数据库（相当于 SQL 中的 USE database）
        conn_->setSchema(database_);

        // 4. 设置连接属性
        conn_->setClientOption("OPT_RECONNECT", "true");       // 自动重连
        conn_->setClientOption("OPT_CONNECT_TIMEOUT", "10");   // 超时时间 10 秒
        conn_->setClientOption("multi_statements", "false");   // 禁止多语句（防注入）

        // 5. 设置字符集为 utf8mb4（支持 emoji 等特殊字符）
        std::unique_ptr<sql::Statement> stmt(conn_->createStatement());
        stmt->execute("SET NAMES utf8mb4");
    }
    catch (const sql::SQLException& e) {
        // MySQL 的错误，转换为我们自己的异常类型
        throw DbException(e.what());
    }
}
```

**为什么要记住连接参数（host_, user_, password_, database_）？**

看 `reconnect()` 方法：

```cpp
void DbConnection::reconnect() {
    if (conn_) {
        conn_->reconnect();  // 有连接对象的快速重连
    } else {
        // 没有连接对象，需要用保存的参数重新建立连接
        sql::mysql::MySQL_Driver* driver = sql::mysql::get_mysql_driver_instance();
        conn_.reset(driver->connect(host_, user_, password_));
        conn_->setSchema(database_);
    }
}
```

**这就是"为未来做准备"的设计思维**：你现在可能觉得 `conn_` 永远不会为空，但万一它空了怎么办？把参数存下来，`reconnect()` 就能自愈。这种设计叫做 **"防御性编程"**——永远假设最坏的情况会发生。

### 2.3 互斥锁 `std::mutex mutex_`：一条连接为什么要加锁？

```cpp
std::mutex mutex_;
```

**这是一个非常容易忽略但极其重要的细节**。

在连接池模式下，一条 `DbConnection` 可能被一个线程借走使用（执行查询），用完后归还到池中，然后被另一个线程借走。但 MySQL Connector/C++ 的连接对象**不是线程安全的**——如果两个线程同时往同一条连接上发 SQL，数据就会乱套。

所以在 `executeQuery` 和 `executeUpdate` 的开头都有：

```cpp
std::lock_guard<std::mutex> lock(mutex_);
```

`lock_guard` 是 C++ 的 RAII 锁：构造时加锁，析构时自动解锁。即使函数中途抛异常，锁也会被释放——不会死锁。**这就是现代 C++ 和 C 的最大区别之一：用对象的生命周期来管理资源，而不是手动管理。**

### 2.4 `QueryResult`：生命周期管理

```cpp
struct QueryResult {
    std::unique_ptr<sql::ResultSet> resultSet;
    std::shared_ptr<class DbConnection> connection;  // 保持连接存活

    sql::ResultSet* operator->() const { return resultSet.get(); }
    sql::ResultSet& operator*()  const { return *resultSet; }
    explicit operator bool()     const { return resultSet != nullptr; }
};
```

**这是整个模块中最精巧的设计之一**。

问题背景：MySQL Connector/C++ 的 `ResultSet` 是"流式"的（forward-only）——它不是一次性把所有结果加载到内存，而是**边读边从连接上拉数据**。这意味着：如果 `ResultSet` 还在被消费，底层的 `DbConnection` 就**不能被归还到连接池**，否则下一个借走这条连接的线程会破坏你的结果集。

`QueryResult` 的解决方案非常优雅：**它把一个 `ResultSet` 和一个 `shared_ptr<DbConnection>` 打包在一起**。只要 `QueryResult` 对象还在作用域内，`shared_ptr` 就持有对连接的一份引用，连接就不会被真正回收。等业务代码读完了 `ResultSet`，`QueryResult` 析构，连接才被归还。

```cpp
// 业务层的使用方式：
auto res = mysqlUtil_.executeQuery("SELECT id FROM users WHERE username = ?", username);
if (res && res->next()) {          // res->next() 通过 operator-> 调用 ResultSet 的方法
    return res->getInt("id");      // 结果集还可以正常使用
}
// res 析构 → QueryResult 析构 → shared_ptr 释放 → 连接归还连接池
```

这个运算符重载（`operator->`, `operator*`, `operator bool`）让 `QueryResult` 用起来**就像它本身就是一个 `ResultSet*`**，但背后自动管理着连接的生命周期。使用者甚至不需要知道连接池的存在。

### 2.5 可变参数模板与参数绑定

```cpp
template<typename... Args>
QueryResult executeQuery(const std::string& sql,
                         std::shared_ptr<DbConnection> self,  // ← 注意这个参数
                         Args&&... args);

template<typename... Args>
int executeUpdate(const std::string& sql, Args&&... args);
```

这两个方法的区别：
- `executeQuery` 返回结果集 → 需要 `QueryResult` 来管理生命周期 → **需要 `self` 参数**（连接指向自己的 `shared_ptr`）
- `executeUpdate` 只返回影响行数 → 不需要 `QueryResult` → **不需要 `self` 参数**

`self` 参数的设计是**一种常见的 C++ 模式**（叫做 "enable_shared_from_this" 的手动版本）。因为 `DbConnection` 内部没有继承 `std::enable_shared_from_this`，所以需要从外部传入 `shared_ptr` 来让 `QueryResult` 持有引用。

**参数绑定（bindParams）**是一个递归的可变参数模板：

```cpp
// 递归终止条件：没有参数了
void bindParams(sql::PreparedStatement*, int) {}

// 通用版本：把任何类型转成字符串绑定
template<typename T, typename... Args>
void bindParams(sql::PreparedStatement* stmt, int index,
                T&& value, Args&&... args) {
    stmt->setString(index, std::to_string(value));
    bindParams(stmt, index + 1, args...);
}

// 特化版本：字符串直接绑定，不经过 to_string
template<typename... Args>
void bindParams(sql::PreparedStatement* stmt, int index,
                const std::string& value, Args&&... args) {
    stmt->setString(index, value);
    bindParams(stmt, index + 1, args...);
}
```

**为什么用 PreparedStatement 而不是字符串拼接 SQL？**

```cpp
// ❌ 错误做法：字符串拼接
std::string sql = "SELECT * FROM users WHERE username = '" + username + "'";
// 如果 username 是 "admin' OR '1'='1"，SQL 就变成了：
// SELECT * FROM users WHERE username = 'admin' OR '1'='1'
// → 这就是 SQL 注入攻击！

// ✅ 正确做法：参数化查询
stmt->setString(1, username);  // 参数值永远不会被当做 SQL 语法执行
```

用一个生活中的类比：字符串拼接就像你直接把人说的话当成命令执行。参数化查询就像你把"人说的话"写在纸上，让数据库只把它当数据处理，而不是当命令执行。

### 2.6 `cleanup()`：优雅清理

```cpp
void DbConnection::cleanup() {
    std::lock_guard<std::mutex> lock(mutex_);
    try {
        if (conn_) {
            // 如果还有未提交的事务，先回滚
            if (!conn_->getAutoCommit()) {
                conn_->rollback();
                conn_->setAutoCommit(true);
            }
            // 消费所有未处理的结果集（MySQL 协议要求）
            std::unique_ptr<sql::Statement> stmt(conn_->createStatement());
            while (stmt->getMoreResults()) {
                auto result = stmt->getResultSet();
                while (result && result->next()) {
                    // 消费完
                }
            }
        }
    } catch (...) {
        // 析构函数不抛异常
    }
}
```

**为什么要消费未处理的结果集？** MySQL 的客户端-服务端协议规定：如果你发了一个查询但没读完结果集，就不能在这条连接上发下一个查询。如果在归还连接前不清理干净，下一个使用者就会遇到莫名其妙的错误。这就像你去图书馆借了一本书，归还之前要把夹在里面的便签纸拿掉。

---

## 第三层：`DbConnectionPool` — 连接池

**文件**: `HttpServer/include/utils/db/DbConnectionPool.h` 和 `HttpServer/src/utils/db/DbConnectionPool.cpp`

### 3.1 为什么需要连接池？

**新手直觉**：每次需要访问数据库时，创建一个新连接，用完了关掉。

**问题**：建立一条 MySQL 连接需要：
1. TCP 三次握手
2. MySQL 握手和认证（username/password 验证）
3. SSL/TLS 协商（如果开启）

整体耗时大约 **10-50ms**。如果你的服务器每秒处理 1000 个请求，每个请求都要查一次数据库，那光建立连接就要花掉 10-50 秒/秒——这比你处理业务逻辑的时间还长。

**连接池的思路**：提前建立好一批连接（比如 10 条），放在一个"池子"里。需要用时从池子里取，用完了还回去。就像共享单车——不需要每人买一辆车，只需要在需要的时候从停车点取，用完了还到停车点。

### 3.2 单例模式：全局只有一个池

```cpp
static DbConnectionPool& getInstance() {
    static DbConnectionPool instance;  // C++11 保证线程安全的懒加载
    return instance;
}
```

**为什么用单例？** 一个程序只需要连接到一个 MySQL 服务器一次。如果创建多个连接池，每个池都连同一个数据库，那是浪费。单例保证全局只有一个池。

**为什么构造函数是 private 的？** 防止外部代码 `new DbConnectionPool()` 绕过 `getInstance()` 创建多个实例。所有访问都必须通过 `getInstance()`。

### 3.3 `getConnection()`：借连接的完整流程

这是整个连接池最核心的方法，让我逐段分析：

```cpp
std::shared_ptr<DbConnection> DbConnectionPool::getConnection() {
    std::shared_ptr<DbConnection> conn;

    // 第一阶段：从队列中取连接（需要锁）
    {
        std::unique_lock<std::mutex> lock(mutex_);
        while (connections_.empty()) {       // 池子空了
            if (!initialized_) {
                throw DbException("Connection pool not initialized");
            }
            cv_.wait(lock);                  // 阻塞等待，直到有人归还连接
        }
        conn = connections_.front();
        connections_.pop();
    }  // 锁在这里释放——后面不需要锁了

    // 第二阶段：在锁外检查连接健康状态
    try {
        if (!conn->ping()) {                 // 连接断了？
            conn->reconnect();               // 尝试重连
        }

        // 第三阶段：返回一个"智能指针"，自定义删除器
        return std::shared_ptr<DbConnection>(conn.get(),
            [this, conn](DbConnection*) {
                // 当业务代码不再使用时，自动归还连接
                std::lock_guard<std::mutex> lock(mutex_);
                connections_.push(conn);     // 放回池子
                cv_.notify_one();            // 通知等待的线程
            });
    }
    catch (...) {
        // 连接坏了，也要放回去（后续健康检查线程会处理）
        std::lock_guard<std::mutex> lock(mutex_);
        connections_.push(conn);
        cv_.notify_one();
        throw;
    }
}
```

这里面有几个精心设计的点：

**① 为什么要在锁外做 ping？**

`ping()` 要发网络请求，可能耗时几秒。如果在锁内做，所有等待连接的线程都会被阻塞。把 ping 放在锁外，其他线程可以继续从池子里取剩余的连接。

**② 自定义删除器（Custom Deleter）**

这是 C++11 `shared_ptr` 的一个高级用法。这个 lambda：
```cpp
[this, conn](DbConnection*) {
    std::lock_guard<std::mutex> lock(mutex_);
    connections_.push(conn);
    cv_.notify_one();
}
```

**不是真正的删除连接**，而是**把连接放回池子**。当业务代码的 `shared_ptr` 引用计数归零时，这个 lambda 被调用，连接自动回到池中。

对于使用者来说，体验就是：
```cpp
auto conn = DbConnectionPool::getInstance().getConnection();
// 使用 conn...
// 当 conn 离开作用域，连接自动归还——无需手动 "returnConnection()"
```

**这种"自动归还"的设计消除了一个最常见的 bug：借了连接忘记还。**

**③ 为什么要在 catch 块中也把连接放回去？**

如果 `ping()` 失败了（连接断了），不能把连接丢了——池子里少了一条连接，最终所有连接都可能丢失。放回去，后续的健康检查线程会发现连接坏了并尝试修复。

### 3.4 健康检查线程

```cpp
DbConnectionPool::DbConnectionPool() {
    checkThread_ = std::thread(&DbConnectionPool::checkConnections, this);
}

DbConnectionPool::~DbConnectionPool() {
    running_ = false;           // 通知线程停止
    if (checkThread_.joinable()) {
        checkThread_.join();     // 等待线程结束
    }
    // 清理所有连接
}
```

`checkConnections()` 每隔 60 秒遍历池中所有连接，ping 一下，断了的就重连。这就像定期体检——不等生病了才发现，而是定期检查，有问题立刻修复。

**设计要点：**
- `std::atomic<bool> running_` 控制线程生命周期——析构时设置 `false`，线程检测到后退出
- 遍历时**复制队列到本地变量**，然后在锁外检查（避免长时间持锁）
- 用循环的 `sleep_for(1秒)` 代替 `sleep_for(60秒)`，这样析构时最多等 1 秒就能退出

---

## 第四层：`MysqlUtil` — 便捷门面

**文件**: `HttpServer/include/utils/MysqlUtil.h`

```cpp
class MysqlUtil {
public:
    static void init(...) {
        http::db::DbConnectionPool::getInstance().init(...);
    }

    template<typename... Args>
    http::db::QueryResult executeQuery(const std::string& sql, Args&&... args) {
        auto conn = http::db::DbConnectionPool::getInstance().getConnection();
        return conn->executeQuery(sql, std::move(conn), std::forward<Args>(args)...);
    }

    template<typename... Args>
    int executeUpdate(const std::string& sql, Args&&... args) {
        auto conn = http::db::DbConnectionPool::getInstance().getConnection();
        return conn->executeUpdate(sql, std::forward<Args>(args)...);
    }
};
```

### 为什么要多这一层？

**这个类是"门面模式"（Facade Pattern）的体现**。它的作用是让业务代码不需要知道连接池的存在。

没有 `MysqlUtil` 时，业务代码需要这样写：
```cpp
auto conn = DbConnectionPool::getInstance().getConnection();
auto result = conn->executeQuery("SELECT ...", self, params...);
```

有了 `MysqlUtil` 后：
```cpp
MysqlUtil util;
auto result = util.executeQuery("SELECT ...", params...);
```

**关键差异**：业务代码不再需要手动处理 `getInstance()`、`self` 参数、`std::move(conn)` 这些细节。`MysqlUtil` 把它们封装起来。这就是 **"封装复杂度"** 的设计原则——把复杂的内部实现藏起来，只暴露简单的接口。

同时，`MysqlUtil` 是一个普通类（不是单例），每个 Handler 可以持有自己的实例。这提供了灵活性——将来如果需要连接多个不同的数据库，可以创建不同的 `MysqlUtil` 实例指向不同的连接池。

---

## 第五层：`RedisClient` — 并行于 MySQL 的另一条线

**文件**: `HttpServer/include/utils/RedisClient.h` 和 `HttpServer/src/utils/RedisClient.cpp`

### 5.1 PImpl 模式：隐藏实现细节

```cpp
// 头文件 (.h)
class RedisClient {
private:
    struct Impl;                        // 只声明，不定义
    std::unique_ptr<Impl> impl_;        // 指针指向实现
};

// 实现文件 (.cpp)
struct RedisClient::Impl {
#ifdef HTTP_SERVER_HAS_HIREDIS
    redisContext* context = nullptr;    // hiredis 的具体类型
#endif
};
```

**为什么这么做？**

hiredis 库的头文件 (`hiredis/hiredis.h`) 包含了很多底层的 C 结构体定义。如果 `RedisClient.h` 直接 `#include <hiredis/hiredis.h>`，那么所有包含 `RedisClient.h` 的文件都会间接引入 hiredis 的所有类型——增加编译时间，而且可能造成命名冲突。

PImpl（Pointer to Implementation）模式把 hiredis 的细节完全隔离在 `.cpp` 文件中。**对于使用者来说，RedisClient 就是一个不透明的对象——你只需要知道它能 set/get/del，不需要知道它内部用了 hiredis。**

这也使得 **可选依赖** 成为可能：
```cpp
#ifdef HTTP_SERVER_HAS_HIREDIS
    // 有 hiredis → 正常使用 Redis
#else
    // 没有 hiredis → 所有方法返回 false
#endif
```

项目不需要 hiredis 也能编译，只是 Redis 功能不可用。这提供了很大的灵活性。

### 5.2 RedisClient vs DbConnection：设计差异

你可能会问：为什么 Redis 没有连接池？

**因为 Redis 和 MySQL 的使用模式不同：**
- MySQL：复杂查询可能耗时几十毫秒到几秒，需要连接池来并发
- Redis：单条命令通常不到 1ms，而且是单线程模型，一条连接足够

在这个项目中，Redis 主要用于 Session 存储和在线用户追踪——操作频率不高，单条连接足够。

---

## 第六层：SessionStorage — 完整的业务应用

**文件**: `HttpServer/include/session/SessionStorage.h` 和 `HttpServer/src/session/SessionStorage.cpp`

这一层展示了数据库模块是如何被实际使用的，以及**策略模式**和**组合模式**的实战应用。

### 6.1 策略模式：三种存储后端

```cpp
class SessionStorage {          // ← 抽象接口（策略）
public:
    virtual void save(std::shared_ptr<Session> session) = 0;
    virtual std::shared_ptr<Session> load(const std::string& sessionId) = 0;
    virtual void remove(const std::string& sessionId) = 0;
};

class MemorySessionStorage : public SessionStorage { ... };   // 纯内存
class RedisSessionStorage : public SessionStorage { ... };    // 纯 Redis
class HybridSessionStorage : public SessionStorage { ... };   // 内存 + Redis
```

**策略模式的核心思想**：定义一组算法，把它们封装起来，让它们可以互相替换。对于 `SessionManager` 来说，它只知道自己有一个 `SessionStorage*`，不关心底层是内存、Redis、还是混合模式。

这样设计的好处是：**如果要加一种新的存储方式（比如存文件、存 SQLite），你只需要写一个新的子类，不需要改 `SessionManager` 的任何代码**。这就是 "对扩展开放，对修改关闭" 的开闭原则。

### 6.2 HybridSessionStorage：本地优先 + Redis 备份

```cpp
void HybridSessionStorage::save(std::shared_ptr<Session> session) {
    // 1. 总是先写内存（快，可靠）
    memoryStorage_->save(session);

    // 2. 尝试写 Redis
    PendingRedisOp op = buildUpsertOp(session);
    if (isRedisHealthy() && redisStorage_) {
        if (redisStorage_->savePayload(op.sessionId, op.payload, op.ttlSeconds)) {
            return;  // Redis 也写成功了，完成
        }
        redisHealthy_ = false;  // Redis 挂了，标记为不健康
    }

    // 3. Redis 不通，把操作排队，等恢复后补发
    enqueuePendingOp(std::move(op));
}
```

**这是一个经典的"降级"模式**：
1. 正常情况：内存 + Redis 双写，数据不丢
2. Redis 挂了：只用内存，写操作排队
3. Redis 恢复：`flushPendingOps()` 补发排队的操作

```cpp
bool HybridSessionStorage::flushPendingOps() {
    // 遍历 pendingSessionOps_ 队列
    // 每个操作：先看 Redis 上的版本号，如果本地版本更新，就覆盖 Redis
    // 用版本号防止多服务器之间的写冲突
}
```

版本号机制保证了：如果多台服务器共享一个 Redis，后写的操作不会被先写的覆盖。每个操作分配一个单调递增的版本号，写 Redis 时检查远程版本是否小于等于本地版本。

---

## 第七层：业务使用 — 看完整的调用链

现在回到业务代码，看整个链路是怎么串起来的：

```cpp
// GomokuServer.cpp - 初始化阶段
void GomokuServer::initialize() {
    // 1. 初始化 MySQL 连接池（全局单例）
    http::MysqlUtil::init("tcp://127.0.0.1:3306", "root", "root", "Gomoku", 10);

    // 2. 初始化 Redis
    initializeRedis();

    // 3. 创建 Session 管理（使用 Redis + 内存混合存储）
    initializeSession();

    // 4. 注册路由
    initializeRouter();
}
```

一条完整的登录请求处理链路：

```
用户 POST /login {username, password}
    ↓
LoginHandler::handle()
    ↓
queryUserId(username, password)                          ← 业务层
    ↓
mysqlUtil_.executeQuery("SELECT id FROM users WHERE ...")  ← MysqlUtil
    ↓
DbConnectionPool::getInstance().getConnection()           ← 连接池
    ↓
conn->executeQuery(sql, self, params...)                  ← 单条连接
    ↓
conn_->prepareStatement(sql)                              ← MySQL 驱动
    ↓
TCP → MySQL 服务器
```

**每一层只做自己该做的事，把其他事情委托给下一层。** 这就是分层架构的精髓。

---

## 总结：从零开始的设计思路

以一个新手的视角，按照时间顺序，设计过程是这样的：

| 步骤 | 做的事情 | 为什么要这么做 |
|------|---------|---------------|
| 1 | 写 `DbException` | 先定义"错误是什么"，统一错误处理 |
| 2 | 写 `DbConnection` | 把一条 MySQL 连接包装成对象——"我需要一个东西代表一条连接" |
| 3 | 加互斥锁 | 发现连接不是线程安全的 → 加锁保护 |
| 4 | 设计 `QueryResult` | 发现 ResultSet 依赖连接 → 打包在一起管理生命周期 |
| 5 | 写 `DbConnectionPool` | 发现频繁建连太慢 → 预建连接 + 复用 |
| 6 | 加健康检查线程 | 发现连接可能断开 → 定期体检 + 自动修复 |
| 7 | 写 `MysqlUtil` | 发现业务代码写得太繁琐 → 封装简化 |
| 8 | 写 `RedisClient` | 需要缓存/会话存储 → 另一条独立的线 |
| 9 | 写 `SessionStorage` | 业务需要会话管理 → 用策略模式组装前面所有东西 |

**关键心得**：
- **不是一次性设计出来的**，而是一层一层往外长的。每次都解决一个具体问题。
- **每一层都建立在上一层的基础上**，但通过抽象接口隔离开来。改动底层不影响上层。
- **好的代码是"刚好够用"的**，不是为了"以后可能需要"而过度设计。看 `MysqlUtil` ——它只有 3 个方法，恰好够用。
