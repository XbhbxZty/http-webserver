#pragma once

#include "Session.h"
#include "../utils/RedisClient.h"

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace http
{
namespace session
{

class SessionStorage
{
public:
    virtual ~SessionStorage() = default;
    virtual void save(std::shared_ptr<Session> session) = 0;
    virtual std::shared_ptr<Session> load(const std::string& sessionId) = 0;
    virtual void remove(const std::string& sessionId) = 0;
};

class MemorySessionStorage : public SessionStorage
{
public:
    void save(std::shared_ptr<Session> session) override;
    std::shared_ptr<Session> load(const std::string& sessionId) override;
    void remove(const std::string& sessionId) override;

private:
    std::unordered_map<std::string, std::shared_ptr<Session>> sessions_;
    std::mutex                                                mutex_;
};

class RedisSessionStorage : public SessionStorage
{
public:
    explicit RedisSessionStorage(std::shared_ptr<http::RedisClient> redisClient,
                                 std::string keyPrefix = "session:");

    void save(std::shared_ptr<Session> session) override;
    std::shared_ptr<Session> load(const std::string& sessionId) override;
    void remove(const std::string& sessionId) override;

    bool isAvailable() const;
    bool savePayload(const std::string& sessionId, const std::string& payload, int ttlSeconds);
    bool loadPayload(const std::string& sessionId, std::string& payload);
    bool removePayload(const std::string& sessionId);

private:
    std::string getRedisKey(const std::string& sessionId) const;

private:
    std::shared_ptr<http::RedisClient> redisClient_;
    std::string                        keyPrefix_;
};

enum class PendingRedisOpType
{
    UpsertSession,
    DeleteSession
};

struct PendingRedisOp
{
    PendingRedisOpType type;
    std::string        sessionId;
    std::string        payload;
    int                ttlSeconds = 0;
    uint64_t           version = 0;
};

class HybridSessionStorage : public SessionStorage
{
public:
    explicit HybridSessionStorage(std::shared_ptr<RedisSessionStorage> redisStorage,
                                  std::unique_ptr<MemorySessionStorage> memoryStorage = std::make_unique<MemorySessionStorage>());

    void save(std::shared_ptr<Session> session) override;
    std::shared_ptr<Session> load(const std::string& sessionId) override;
    void remove(const std::string& sessionId) override;

    void setRedisHealthy(bool healthy);
    bool isRedisHealthy() const;
    bool flushPendingOps();
    bool hasPendingOps() const;

private:
    PendingRedisOp buildUpsertOp(std::shared_ptr<Session> session);
    PendingRedisOp buildDeleteOp(const std::string& sessionId);
    void enqueuePendingOp(PendingRedisOp op);
    uint64_t nextVersion();
    void rememberVersion(const std::string& sessionId, uint64_t version);
    uint64_t getRememberedVersion(const std::string& sessionId) const;

private:
    std::shared_ptr<RedisSessionStorage>          redisStorage_;
    std::unique_ptr<MemorySessionStorage>         memoryStorage_;
    std::deque<PendingRedisOp>                    pendingSessionOps_;
    mutable std::mutex                            pendingMutex_;
    std::unordered_map<std::string, uint64_t>     sessionVersions_;
    std::atomic<uint64_t>                         sessionVersionCounter_{0};
    std::atomic<bool>                             redisHealthy_{false};
};

} // namespace session
} // namespace http
