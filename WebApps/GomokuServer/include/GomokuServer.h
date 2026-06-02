#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "AiGame.h"
#include "../../../HttpServer/include/http/HttpServer.h"
#include "../../../HttpServer/include/session/SessionStorage.h"
#include "../../../HttpServer/include/utils/FileUtil.h"
#include "../../../HttpServer/include/utils/JsonUtil.h"
#include "../../../HttpServer/include/utils/MysqlUtil.h"
#include "../../../HttpServer/include/utils/RedisClient.h"

class LoginHandler;
class EntryHandler;
class RegisterHandler;
class MenuHandler;
class AiGameStartHandler;
class LogoutHandler;
class AiGameMoveHandler;
class GameBackendHandler;

#define DURING_GAME 1
#define GAME_OVER 2

#define MAX_AIBOT_NUM 4096

class GomokuServer
{
public:
    struct PresenceInfo
    {
        std::string sessionId;
        bool        online = false;
        bool        dirty = false;
        uint64_t    version = 0;
    };

    GomokuServer(int port,
                 const std::string& name,
                 muduo::net::TcpServer::Option option = muduo::net::TcpServer::kNoReusePort);

    void setThreadNum(int numThreads);
    void start();

private:
    void initialize();
    void initializeRedis();
    void initializeSession();
    void initializeRedisRecoveryTask();
    void initializeRouter();
    void initializeMiddleware();
    void initializeStaticPageCache();
    bool loadStaticPage(const std::string& pageKey, const std::string& filePath);
    std::string getStaticPage(const std::string& pageKey);
    bool reloadStaticPage(const std::string& pageKey);
    bool reloadAllStaticPages();
    bool isRedisAvailable() const;
    bool shouldUseRedis();
    void reportRedisFailure();
    void reportRedisRecovery();
    bool tryReconnectRedis();
    bool recoverRedisState();
    void onRedisRecoveryTimer();
    bool syncPresenceToRedis();
    bool markUserOnline(int userId, const std::string& sessionId, int ttlSeconds = 3600);
    bool isUserOnline(int userId, const std::string& sessionId = std::string());
    void markUserOffline(int userId);
    std::string getOnlineUserKey(int userId) const;
    uint64_t nextPresenceVersion();

    void setSessionManager(std::unique_ptr<http::session::SessionManager> manager)
    {
        httpServer_.setSessionManager(std::move(manager));
    }

    http::session::SessionManager* getSessionManager() const
    {
        return httpServer_.getSessionManager();
    }

    void restartChessGameVsAi(const http::HttpRequest& req, http::HttpResponse* resp);
    void getBackendData(const http::HttpRequest& req, http::HttpResponse* resp);

    void packageResp(const std::string& version, http::HttpResponse::HttpStatusCode statusCode,
                     const std::string& statusMsg, bool close, const std::string& contentType,
                     int contentLen, const std::string& body, http::HttpResponse* resp);

    int getMaxOnline() const
    {
        return maxOnline_.load();
    }

    int getCurOnline() const;

    void updateMaxOnline(int online)
    {
        maxOnline_ = std::max(maxOnline_.load(), online);
    }

    int getUserCount()
    {
        std::string sql = "SELECT COUNT(*) as count FROM users";

        sql::ResultSet* res = mysqlUtil_.executeQuery(sql);
        if (res->next())
        {
            return res->getInt("count");
        }
        return 0;
    }

private:
    friend class EntryHandler;
    friend class LoginHandler;
    friend class RegisterHandler;
    friend class MenuHandler;
    friend class AiGameStartHandler;
    friend class LogoutHandler;
    friend class AiGameMoveHandler;
    friend class GameBackendHandler;

private:
    enum GameType
    {
        NO_GAME = 0,
        MAN_VS_AI = 1,
        MAN_VS_MAN = 2
    };

    http::HttpServer                                  httpServer_;
    http::MysqlUtil                                   mysqlUtil_;
    std::shared_ptr<http::RedisClient>                redisClient_;
    http::session::HybridSessionStorage*              hybridSessionStorage_ = nullptr;
    std::unordered_map<int, std::shared_ptr<AiGame>>  aiGames_;
    std::mutex                                        mutexForAiGames_;
    std::unordered_map<int, PresenceInfo>             onlineUsers_;
    mutable std::mutex                                mutexForOnlineUsers_;
    std::unordered_map<std::string, std::string>      staticPagePathMap_;
    std::unordered_map<std::string, std::string>      staticPageCache_;
    std::mutex                                        mutexForStaticPageCache_;
    std::atomic<int>                                  maxOnline_;
    std::atomic<bool>                                 redisHealthy_{false};
    std::atomic<bool>                                 redisRecovering_{false};
    std::atomic<int>                                  redisFailureCount_{0};
    std::atomic<uint64_t>                             presenceVersionCounter_{0};
    mutable std::mutex                                redisStateMutex_;
    std::chrono::steady_clock::time_point             lastRedisFailureTime_{};
    std::chrono::steady_clock::time_point             lastRedisReconnectAttemptTime_{};
};
