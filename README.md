# http-webserver

这是我的 C++ HTTP 服务框架学习与实践项目。项目基于 Muduo 的事件驱动网络模型，实现了一套可复用的 HTTP 服务端基础设施，并提供了一个在线五子棋应用作为完整示例。

我将这个仓库用于梳理 Linux 网络编程、HTTP 报文处理、路由分发、Session 管理、数据库连接池、Redis 降级恢复和 HTTPS 等知识点。当前项目面向 Linux 环境开发和运行，推荐在 Ubuntu 虚拟机中完成编译、调试与部署。

> 本仓库基于 KamaCoder 的 Kama-HTTPServer 学习项目整理和实践，仅用于个人学习。原项目介绍可参考 [KamaCoder 知识星球](https://programmercarl.com/other/kstar.html)。

## 功能概览

### HTTP 服务框架

- 基于 Muduo `TcpServer` 和 `EventLoop` 处理并发连接
- 使用状态机增量解析 HTTP 请求行、请求头和请求体
- 封装 `HttpRequest` 与 `HttpResponse`
- 支持静态路由和形如 `/users/:id` 的动态路由
- 支持处理器对象和回调函数两种路由注册方式
- 提供中间件链，并内置 CORS 中间件
- 支持 Cookie Session 管理
- 封装 OpenSSL，为 HTTPS 扩展提供基础能力

### 数据存储

- 使用 MySQL 保存注册用户
- 实现 MySQL 连接池和连接健康检查
- 使用 Redis 持久化 Session 和在线状态
- Redis 不可用时自动降级到内存存储
- Redis 恢复后定时重连，并同步待处理的 Session 和在线状态

### 五子棋示例应用

- 用户注册、登录和退出
- 基于 Session 的登录状态校验
- 在线用户数、历史峰值和注册用户数统计
- 人机五子棋对局、落子和重新开始
- 静态页面预加载和内存缓存

## 项目结构

```text
.
├── HttpServer/                    # 可复用的 HTTP 服务框架
│   ├── include/
│   │   ├── http/                  # 请求、响应、上下文和服务器
│   │   ├── middleware/            # 中间件与 CORS
│   │   ├── router/                # 路由分发
│   │   ├── session/               # Session 管理与存储
│   │   ├── ssl/                   # OpenSSL 封装
│   │   └── utils/                 # MySQL、Redis 和通用工具
│   └── src/
├── WebApps/
│   └── GomokuServer/              # 基于框架实现的五子棋应用
│       ├── include/
│       ├── resource/              # HTML 页面
│       └── src/
├── ARCHITECTURE_FLOW.md           # 架构与请求链路流程图
├── CMakeLists.txt
└── README.md
```

更完整的模块关系、请求处理时序和路由分发表见 [ARCHITECTURE_FLOW.md](./ARCHITECTURE_FLOW.md)。

## 环境要求

推荐环境：

- Ubuntu 24.04 LTS
- C++17
- CMake 3.10 或更高版本
- Muduo
- OpenSSL
- MySQL Server、MySQL Connector/C++ 和 MySQL Client
- nlohmann/json
- hiredis 与 Redis Server，可选但推荐安装

Redis 属于可选依赖。缺少 hiredis 或 Redis 服务暂时不可用时，项目仍可以使用进程内存保存 Session。MySQL 是用户注册和登录功能的必要依赖。

## Ubuntu 虚拟机部署

### 1. 克隆仓库

```bash
mkdir -p ~/src
cd ~/src
git clone https://github.com/XbhbxZty/http-webserver.git
cd http-webserver
```

### 2. 安装系统依赖

```bash
sudo apt update
sudo apt install -y \
  build-essential cmake git libboost-dev \
  libssl-dev libmysqlcppconn-dev default-libmysqlclient-dev \
  nlohmann-json3-dev libhiredis-dev \
  mysql-server redis-server

sudo systemctl enable --now mysql redis-server
```

如果系统提示找不到部分软件包，可以先启用 Ubuntu `universe` 软件源：

```bash
sudo add-apt-repository universe
sudo apt update
```

### 3. 编译并安装 Muduo

```bash
cd ~/src
git clone https://github.com/chenshuo/muduo.git
cd muduo

cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr/local
cmake --build build -j"$(nproc)"
sudo cmake --install build
sudo ldconfig
```

### 4. 初始化 MySQL

当前示例代码在 `WebApps/GomokuServer/src/GomokuServer.cpp` 中连接本机 MySQL。为了避免让应用直接使用 MySQL `root` 用户，建议创建专用账号：

```bash
sudo mysql
```

```sql
CREATE DATABASE IF NOT EXISTS Gomoku CHARACTER SET utf8mb4;

CREATE USER IF NOT EXISTS 'gomoku'@'127.0.0.1'
IDENTIFIED BY 'replace-with-a-password';

GRANT ALL PRIVILEGES ON Gomoku.* TO 'gomoku'@'127.0.0.1';
FLUSH PRIVILEGES;

USE Gomoku;

CREATE TABLE IF NOT EXISTS users (
    id INT NOT NULL AUTO_INCREMENT PRIMARY KEY,
    username VARCHAR(255) NOT NULL UNIQUE,
    password VARCHAR(255) NOT NULL
);
```

随后将 `WebApps/GomokuServer/src/GomokuServer.cpp` 中的数据库账号和密码改为刚刚创建的账号。当前配置仅适合本地学习环境，后续计划改为从环境变量读取。

### 5. 编译项目

```bash
cd ~/src/http-webserver
cmake -S . -B build
cmake --build build -j"$(nproc)"
```

### 6. 启动服务

```bash
cd ~/src/http-webserver/build
./simple_server -p 8080
```

浏览器访问：

```text
http://<虚拟机 IP>:8080
```

程序需要从 `build/` 目录启动，因为示例应用当前使用相对于构建目录的路径读取 `WebApps/GomokuServer/resource/` 下的 HTML 文件。

如果虚拟机启用了防火墙，需要开放端口：

```bash
sudo ufw allow 8080/tcp
```

## 常用路由

| 方法 | 路径 | 说明 |
| --- | --- | --- |
| `GET` | `/`、`/entry` | 入口页面 |
| `POST` | `/register` | 用户注册 |
| `POST` | `/login` | 用户登录 |
| `POST` | `/user/logout` | 用户退出 |
| `GET` | `/menu` | 登录后菜单 |
| `GET` | `/aiBot/start` | 进入人机对局 |
| `POST` | `/aiBot/move` | 提交一次落子 |
| `GET` | `/aiBot/restart` | 重新开始对局 |
| `GET` | `/backend` | 后台统计页面 |
| `GET` | `/backend_data` | 后台统计 JSON 数据 |

## 日常同步

我在 Windows 上修改源码后，通过 Git 推送到远程仓库：

```powershell
git add .
git commit -m "Describe the change"
git push
```

在 Ubuntu 虚拟机中拉取更新并重新编译：

```bash
cd ~/src/http-webserver
git pull
cmake --build build -j"$(nproc)"
```

## 当前改进方向

- 将数据库地址、账号和密码迁移到环境变量或配置文件
- 补充数据库初始化脚本和自动化部署脚本
- 为 HTTP 解析、路由和 Session 存储增加自动化测试
- 完善 HTTPS 启用方式和证书配置说明
- 对注册流程中的 SQL 拼接进行参数化改造

