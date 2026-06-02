#include "../include/handlers/AiGameMoveHandler.h"
#include "../include/handlers/AiGameStartHandler.h"
#include "../include/handlers/EntryHandler.h"
#include "../include/handlers/GameBackendHandler.h"
#include "../include/handlers/LoginHandler.h"
#include "../include/handlers/LogoutHandler.h"
#include "../include/handlers/MenuHandler.h"
#include "../include/handlers/RegisterHandler.h"
#include "../include/GomokuServer.h"
#include "../../../HttpServer/include/http/HttpRequest.h"
#include "../../../HttpServer/include/http/HttpResponse.h"
#include "../../../HttpServer/include/http/HttpServer.h"

using namespace http;

namespace
{
const char* kNotFoundPageKey = "not_found";
const char* kRedisHost = "127.0.0.1";
const int kRedisPort = 6379;
const int kDefaultSessionTtlSeconds = 3600;
const int kRedisFailureThreshold = 3;
const int kRedisReconnectIntervalSeconds = 5;
}

GomokuServer::GomokuServer(int port,
                           const std::string& name,
                           muduo::net::TcpServer::Option option)
    : httpServer_(port, name, option)
    , maxOnline_(0)
{
    initialize();
}

void GomokuServer::setThreadNum(int numThreads)
{
    httpServer_.setThreadNum(numThreads);
}

void GomokuServer::start()
{
    httpServer_.start();
}

void GomokuServer::initialize()
{
    http::MysqlUtil::init("tcp://127.0.0.1:3306", "root", "root", "Gomoku", 10);
    initializeRedis();
    initializeStaticPageCache();
    initializeSession();
    initializeRedisRecoveryTask();
    initializeMiddleware();
    initializeRouter();
}

void GomokuServer::initializeRedis()
{
    redisClient_ = std::make_shared<http::RedisClient>(kRedisHost, kRedisPort);
    redisHealthy_ = redisClient_->connect();
    if (!redisHealthy_)
    {
        LOG_WARN << "Redis unavailable at startup, falling back to hybrid in-memory mode";
        return;
    }

    LOG_INFO << "Redis connected for session and presence storage";
}

void GomokuServer::initializeSession()
{
    auto redisStorage = std::make_shared<http::session::RedisSessionStorage>(redisClient_);
    auto hybridStorage = std::make_unique<http::session::HybridSessionStorage>(redisStorage);
    hybridStorage->setRedisHealthy(redisHealthy_.load());
    hybridSessionStorage_ = hybridStorage.get();

    std::unique_ptr<http::session::SessionStorage> sessionStorage = std::move(hybridStorage);
    auto sessionManager = std::make_unique<http::session::SessionManager>(std::move(sessionStorage));
    setSessionManager(std::move(sessionManager));
}

void GomokuServer::initializeRedisRecoveryTask()
{
    httpServer_.getLoop()->runEvery(kRedisReconnectIntervalSeconds,
        [this]() {
            onRedisRecoveryTimer();
        });
}

void GomokuServer::initializeMiddleware()
{
    auto corsMiddleware = std::make_shared<http::middleware::CorsMiddleware>();
    httpServer_.addMiddleware(corsMiddleware);
}

void GomokuServer::initializeStaticPageCache()
{
    std::lock_guard<std::mutex> lock(mutexForStaticPageCache_);

    staticPagePathMap_.clear();
    staticPageCache_.clear();

    staticPagePathMap_["entry"] = "../WebApps/GomokuServer/resource/entry.html";
    staticPagePathMap_["menu"] = "../WebApps/GomokuServer/resource/menu.html";
    staticPagePathMap_["backend"] = "../WebApps/GomokuServer/resource/Backend.html";
    staticPagePathMap_["ai_game"] = "../WebApps/GomokuServer/resource/ChessGameVsAi.html";
    staticPagePathMap_[kNotFoundPageKey] = "../WebApps/GomokuServer/resource/NotFound.html";

    for (const auto& entry : staticPagePathMap_)
    {
        loadStaticPage(entry.first, entry.second);
    }
}

bool GomokuServer::loadStaticPage(const std::string& pageKey, const std::string& filePath)
{
    FileUtil fileOperator(filePath);
    if (!fileOperator.isValid())
    {
        LOG_WARN << filePath << " not exist.";
        return false;
    }

    std::vector<char> buffer(fileOperator.size());
    fileOperator.readFile(buffer);
    staticPageCache_[pageKey] = std::string(buffer.data(), buffer.size());
    return true;
}

std::string GomokuServer::getStaticPage(const std::string& pageKey)
{
    std::lock_guard<std::mutex> lock(mutexForStaticPageCache_);

    auto cacheIt = staticPageCache_.find(pageKey);
    if (cacheIt != staticPageCache_.end())
    {
        return cacheIt->second;
    }

    auto pathIt = staticPagePathMap_.find(pageKey);
    if (pathIt != staticPagePathMap_.end() && loadStaticPage(pageKey, pathIt->second))
    {
        return staticPageCache_.at(pageKey);
    }

    auto notFoundIt = staticPageCache_.find(kNotFoundPageKey);
    if (notFoundIt != staticPageCache_.end())
    {
        return notFoundIt->second;
    }

    static const std::string emptyPage;
    return emptyPage;
}

bool GomokuServer::reloadStaticPage(const std::string& pageKey)
{
    std::lock_guard<std::mutex> lock(mutexForStaticPageCache_);

    auto pathIt = staticPagePathMap_.find(pageKey);
    if (pathIt == staticPagePathMap_.end())
    {
        return false;
    }

    return loadStaticPage(pageKey, pathIt->second);
}

bool GomokuServer::reloadAllStaticPages()
{
    std::lock_guard<std::mutex> lock(mutexForStaticPageCache_);

    bool success = true;
    for (const auto& entry : staticPagePathMap_)
    {
        success = loadStaticPage(entry.first, entry.second) && success;
    }
    return success;
}

bool GomokuServer::isRedisAvailable() const
{
    return redisClient_ && redisClient_->isConnected() && redisHealthy_.load();
}

bool GomokuServer::shouldUseRedis()
{
    if (!redisClient_)
    {
        return false;
    }

    if (redisHealthy_.load())
    {
        if (!redisClient_->isConnected())
        {
            reportRedisFailure();
            return false;
        }
        return true;
    }

    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(redisStateMutex_);
    if (lastRedisReconnectAttemptTime_.time_since_epoch().count() == 0 ||
        now - lastRedisReconnectAttemptTime_ >= std::chrono::seconds(kRedisReconnectIntervalSeconds))
    {
        lastRedisReconnectAttemptTime_ = now;
        return recoverRedisState();
    }

    return false;
}

void GomokuServer::reportRedisFailure()
{
    lastRedisFailureTime_ = std::chrono::steady_clock::now();
    int failureCount = ++redisFailureCount_;
    if (failureCount < kRedisFailureThreshold && redisClient_ && redisClient_->isConnected())
    {
        return;
    }

    redisHealthy_ = false;
    if (hybridSessionStorage_)
    {
        hybridSessionStorage_->setRedisHealthy(false);
    }
}

void GomokuServer::reportRedisRecovery()
{
    redisHealthy_ = true;
    redisFailureCount_ = 0;
    if (hybridSessionStorage_)
    {
        hybridSessionStorage_->setRedisHealthy(true);
    }
}

bool GomokuServer::tryReconnectRedis()
{
    if (!redisClient_)
    {
        return false;
    }

    if (!redisClient_->reconnect())
    {
        reportRedisFailure();
        return false;
    }

    return true;
}

void GomokuServer::onRedisRecoveryTimer()
{
    if (redisHealthy_.load() || redisRecovering_.load())
    {
        return;
    }

    recoverRedisState();
}

bool GomokuServer::recoverRedisState()
{
    bool expected = false;
    if (!redisRecovering_.compare_exchange_strong(expected, true))
    {
        return redisHealthy_.load();
    }

    bool success = false;
    do
    {
        if (!tryReconnectRedis())
        {
            break;
        }

        if (hybridSessionStorage_)
        {
            hybridSessionStorage_->setRedisHealthy(true);
            if (!hybridSessionStorage_->flushPendingOps())
            {
                break;
            }
        }

        if (!syncPresenceToRedis())
        {
            break;
        }

        reportRedisRecovery();
        success = true;
    } while (false);

    if (!success)
    {
        if (hybridSessionStorage_)
        {
            hybridSessionStorage_->setRedisHealthy(false);
        }
        redisHealthy_ = false;
    }

    redisRecovering_ = false;
    return success;
}

bool GomokuServer::syncPresenceToRedis()
{
    if (!redisClient_ || !redisClient_->isConnected())
    {
        return false;
    }

    std::vector<int> removableUsers;
    std::lock_guard<std::mutex> lock(mutexForOnlineUsers_);
    for (auto& entry : onlineUsers_)
    {
        const int userId = entry.first;
        PresenceInfo& presence = entry.second;
        if (!presence.dirty)
        {
            continue;
        }

        bool ok = presence.online
            ? redisClient_->setEx(getOnlineUserKey(userId), kDefaultSessionTtlSeconds, presence.sessionId)
            : redisClient_->del(getOnlineUserKey(userId));
        if (!ok)
        {
            reportRedisFailure();
            return false;
        }

        presence.dirty = false;
        if (!presence.online)
        {
            removableUsers.push_back(userId);
        }
    }

    for (int userId : removableUsers)
    {
        onlineUsers_.erase(userId);
    }

    return true;
}

bool GomokuServer::markUserOnline(int userId, const std::string& sessionId, int ttlSeconds)
{
    const bool useRedis = shouldUseRedis();
    bool redisSynced = false;

    {
        std::lock_guard<std::mutex> lock(mutexForOnlineUsers_);
        auto it = onlineUsers_.find(userId);
        if (it != onlineUsers_.end() && it->second.online && it->second.sessionId != sessionId)
        {
            return false;
        }
    }

    if (useRedis)
    {
        std::string existingSessionId;
        if (redisClient_->get(getOnlineUserKey(userId), existingSessionId) && existingSessionId != sessionId)
        {
            return false;
        }

        redisSynced = redisClient_->setEx(getOnlineUserKey(userId), ttlSeconds, sessionId);
        if (!redisSynced)
        {
            reportRedisFailure();
        }
    }

    std::lock_guard<std::mutex> lock(mutexForOnlineUsers_);
    PresenceInfo& presence = onlineUsers_[userId];
    presence.sessionId = sessionId;
    presence.online = true;
    presence.version = nextPresenceVersion();
    presence.dirty = !redisSynced;
    return true;
}

bool GomokuServer::isUserOnline(int userId, const std::string& sessionId)
{
    if (shouldUseRedis())
    {
        std::string existingSessionId;
        if (redisClient_->get(getOnlineUserKey(userId), existingSessionId))
        {
            return sessionId.empty() ? true : existingSessionId != sessionId;
        }
        if (!redisClient_->isConnected())
        {
            reportRedisFailure();
        }
    }

    std::lock_guard<std::mutex> lock(mutexForOnlineUsers_);
    auto it = onlineUsers_.find(userId);
    if (it == onlineUsers_.end() || !it->second.online)
    {
        return false;
    }
    return sessionId.empty() ? true : it->second.sessionId != sessionId;
}

void GomokuServer::markUserOffline(int userId)
{
    const bool useRedis = shouldUseRedis();
    bool redisDeleted = false;
    if (useRedis)
    {
        redisDeleted = redisClient_->del(getOnlineUserKey(userId));
        if (!redisDeleted)
        {
            reportRedisFailure();
        }
    }

    std::lock_guard<std::mutex> lock(mutexForOnlineUsers_);
    auto it = onlineUsers_.find(userId);
    if (it == onlineUsers_.end())
    {
        return;
    }

    it->second.online = false;
    it->second.version = nextPresenceVersion();
    it->second.dirty = !redisDeleted;
    if (redisDeleted)
    {
        onlineUsers_.erase(it);
    }
}

std::string GomokuServer::getOnlineUserKey(int userId) const
{
    return "user:" + std::to_string(userId) + ":online";
}

uint64_t GomokuServer::nextPresenceVersion()
{
    return ++presenceVersionCounter_;
}

int GomokuServer::getCurOnline() const
{
    std::lock_guard<std::mutex> lock(mutexForOnlineUsers_);
    int count = 0;
    for (const auto& entry : onlineUsers_)
    {
        if (entry.second.online)
        {
            ++count;
        }
    }
    return count;
}

void GomokuServer::initializeRouter()
{
    httpServer_.Get("/", std::make_shared<EntryHandler>(this));
    httpServer_.Get("/entry", std::make_shared<EntryHandler>(this));
    httpServer_.Post("/login", std::make_shared<LoginHandler>(this));
    httpServer_.Post("/register", std::make_shared<RegisterHandler>(this));
    httpServer_.Post("/user/logout", std::make_shared<LogoutHandler>(this));
    httpServer_.Get("/menu", std::make_shared<MenuHandler>(this));
    httpServer_.Get("/aiBot/start", std::make_shared<AiGameStartHandler>(this));
    httpServer_.Post("/aiBot/move", std::make_shared<AiGameMoveHandler>(this));
    httpServer_.Get("/aiBot/restart",
        [this](const http::HttpRequest& req, http::HttpResponse* resp) {
            restartChessGameVsAi(req, resp);
        });

    httpServer_.Get("/backend", std::make_shared<GameBackendHandler>(this));
    httpServer_.Get("/backend_data", [this](const http::HttpRequest& req, http::HttpResponse* resp) {
        getBackendData(req, resp);
    });
}

void GomokuServer::restartChessGameVsAi(const http::HttpRequest& req, http::HttpResponse* resp)
{
    auto session = getSessionManager()->getSession(req, resp);
    if (session->getValue("isLoggedIn") != "true")
    {
        json errorResp;
        errorResp["status"] = "error";
        errorResp["message"] = "Unauthorized";
        std::string errorBody = errorResp.dump(4);

        packageResp(req.getVersion(), http::HttpResponse::k401Unauthorized,
                    "Unauthorized", true, "application/json", errorBody.size(),
                    errorBody, resp);
        return;
    }

    int userId = std::stoi(session->getValue("userId"));
    markUserOnline(userId, session->getId());
    {
        std::lock_guard<std::mutex> lock(mutexForAiGames_);
        if (aiGames_.find(userId) != aiGames_.end())
            aiGames_.erase(userId);
        aiGames_[userId] = std::make_shared<AiGame>(userId);
    }

    json successResp;
    successResp["status"] = "ok";
    successResp["message"] = "restart successful";
    successResp["userId"] = userId;
    std::string successBody = successResp.dump(4);
    packageResp(req.getVersion(), http::HttpResponse::k200Ok, "OK", false, "application/json", successBody.size(), successBody, resp);
}

void GomokuServer::getBackendData(const http::HttpRequest& req, http::HttpResponse* resp)
{
    try
    {
        int curOnline = getCurOnline();
        LOG_INFO << "当前在线人数: " << curOnline;

        int maxOnline = getMaxOnline();
        LOG_INFO << "历史最高在线人数: " << maxOnline;

        int totalUser = getUserCount();
        LOG_INFO << "已注册用户总数: " << totalUser;

        nlohmann::json respBody;
        respBody = {
            {"curOnline", curOnline},
            {"maxOnline", maxOnline},
            {"totalUser", totalUser}
        };

        std::string responseStr = respBody.dump(4);

        resp->setStatusLine(req.getVersion(), http::HttpResponse::k200Ok, "OK");
        resp->setContentType("application/json");
        resp->setBody(responseStr);
        resp->setContentLength(responseStr.size());
        resp->setCloseConnection(false);

        LOG_INFO << "Backend data response prepared successfully";
    }
    catch (const std::exception& e)
    {
        LOG_ERROR << "Error in getBackendData: " << e.what();

        nlohmann::json errorBody = {
            {"error", "Internal Server Error"},
            {"message", e.what()}
        };

        std::string errorStr = errorBody.dump();
        resp->setStatusCode(http::HttpResponse::k500InternalServerError);
        resp->setStatusMessage("Internal Server Error");
        resp->setContentType("application/json");
        resp->setBody(errorStr);
        resp->setContentLength(errorStr.size());
        resp->setCloseConnection(true);
    }
}

void GomokuServer::packageResp(const std::string& version,
                               http::HttpResponse::HttpStatusCode statusCode,
                               const std::string& statusMsg,
                               bool close,
                               const std::string& contentType,
                               int contentLen,
                               const std::string& body,
                               http::HttpResponse* resp)
{
    if (resp == nullptr)
    {
        LOG_ERROR << "Response pointer is null";
        return;
    }

    try
    {
        resp->setVersion(version);
        resp->setStatusCode(statusCode);
        resp->setStatusMessage(statusMsg);
        resp->setCloseConnection(close);
        resp->setContentType(contentType);
        resp->setContentLength(contentLen);
        resp->setBody(body);
    }
    catch (const std::exception& e)
    {
        LOG_ERROR << "Error in packageResp: " << e.what();
        resp->setStatusCode(http::HttpResponse::k500InternalServerError);
        resp->setStatusMessage("Internal Server Error");
        resp->setCloseConnection(true);
    }
}




