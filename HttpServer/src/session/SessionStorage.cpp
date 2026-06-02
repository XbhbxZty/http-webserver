#include "../include/session/SessionStorage.h"

#include "../include/utils/JsonUtil.h"

#include <algorithm>

namespace http
{
namespace session
{
namespace
{
std::string buildSessionPayload(std::shared_ptr<Session> session, uint64_t version)
{
    json payload;
    payload["sessionId"] = session->getId();
    payload["maxAge"] = session->getMaxAge();
    payload["version"] = version;
    payload["data"] = session->getData();
    return payload.dump();
}

uint64_t extractPayloadVersion(const std::string& payload)
{
    json parsed = json::parse(payload, nullptr, false);
    if (parsed.is_discarded())
    {
        return 0;
    }
    return parsed.value("version", static_cast<uint64_t>(0));
}

std::shared_ptr<Session> buildSessionFromPayload(const std::string& sessionId, const std::string& payload)
{
    json parsed = json::parse(payload, nullptr, false);
    if (parsed.is_discarded())
    {
        return nullptr;
    }

    int maxAge = parsed.value("maxAge", 3600);
    auto session = std::make_shared<Session>(sessionId, nullptr, maxAge);
    if (parsed.contains("data") && parsed["data"].is_object())
    {
        session->setData(parsed["data"].get<std::unordered_map<std::string, std::string>>());
    }
    session->refresh();
    return session;
}
}

void MemorySessionStorage::save(std::shared_ptr<Session> session)
{
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_[session->getId()] = session;
}

std::shared_ptr<Session> MemorySessionStorage::load(const std::string& sessionId)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(sessionId);
    if (it != sessions_.end())
    {
        if (!it->second->isExpired())
        {
            return it->second;
        }
        sessions_.erase(it);
    }

    return nullptr;
}

void MemorySessionStorage::remove(const std::string& sessionId)
{
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.erase(sessionId);
}

RedisSessionStorage::RedisSessionStorage(std::shared_ptr<http::RedisClient> redisClient,
                                         std::string keyPrefix)
    : redisClient_(std::move(redisClient))
    , keyPrefix_(std::move(keyPrefix))
{}

void RedisSessionStorage::save(std::shared_ptr<Session> session)
{
    savePayload(session->getId(), buildSessionPayload(session, 0), session->getMaxAge());
}

std::shared_ptr<Session> RedisSessionStorage::load(const std::string& sessionId)
{
    std::string payload;
    if (!loadPayload(sessionId, payload))
    {
        return nullptr;
    }

    auto session = buildSessionFromPayload(sessionId, payload);
    if (!session)
    {
        removePayload(sessionId);
    }
    return session;
}

void RedisSessionStorage::remove(const std::string& sessionId)
{
    removePayload(sessionId);
}

bool RedisSessionStorage::isAvailable() const
{
    return redisClient_ && redisClient_->isConnected();
}

bool RedisSessionStorage::savePayload(const std::string& sessionId, const std::string& payload, int ttlSeconds)
{
    if (!isAvailable())
    {
        return false;
    }
    return redisClient_->setEx(getRedisKey(sessionId), ttlSeconds, payload);
}

bool RedisSessionStorage::loadPayload(const std::string& sessionId, std::string& payload)
{
    if (!isAvailable())
    {
        return false;
    }
    return redisClient_->get(getRedisKey(sessionId), payload);
}

bool RedisSessionStorage::removePayload(const std::string& sessionId)
{
    if (!isAvailable())
    {
        return false;
    }
    return redisClient_->del(getRedisKey(sessionId));
}

std::string RedisSessionStorage::getRedisKey(const std::string& sessionId) const
{
    return keyPrefix_ + sessionId;
}

HybridSessionStorage::HybridSessionStorage(std::shared_ptr<RedisSessionStorage> redisStorage,
                                           std::unique_ptr<MemorySessionStorage> memoryStorage)
    : redisStorage_(std::move(redisStorage))
    , memoryStorage_(std::move(memoryStorage))
    , redisHealthy_(redisStorage_ && redisStorage_->isAvailable())
{}

void HybridSessionStorage::save(std::shared_ptr<Session> session)
{
    memoryStorage_->save(session);

    PendingRedisOp op = buildUpsertOp(session);
    if (isRedisHealthy() && redisStorage_)
    {
        if (redisStorage_->savePayload(op.sessionId, op.payload, op.ttlSeconds))
        {
            return;
        }
        redisHealthy_ = false;
    }

    enqueuePendingOp(std::move(op));
}

std::shared_ptr<Session> HybridSessionStorage::load(const std::string& sessionId)
{
    if (isRedisHealthy() && redisStorage_)
    {
        std::string payload;
        if (redisStorage_->loadPayload(sessionId, payload))
        {
            auto session = buildSessionFromPayload(sessionId, payload);
            if (session)
            {
                memoryStorage_->save(session);
                rememberVersion(sessionId, extractPayloadVersion(payload));
                return session;
            }
            redisStorage_->removePayload(sessionId);
        }
        else if (!redisStorage_->isAvailable())
        {
            redisHealthy_ = false;
        }
        else
        {
            auto memorySession = memoryStorage_->load(sessionId);
            if (memorySession)
            {
                PendingRedisOp op = buildUpsertOp(memorySession);
                if (!redisStorage_->savePayload(op.sessionId, op.payload, op.ttlSeconds))
                {
                    redisHealthy_ = false;
                    enqueuePendingOp(std::move(op));
                }
            }
            return memorySession;
        }
    }

    return memoryStorage_->load(sessionId);
}

void HybridSessionStorage::remove(const std::string& sessionId)
{
    memoryStorage_->remove(sessionId);

    PendingRedisOp op = buildDeleteOp(sessionId);
    if (isRedisHealthy() && redisStorage_)
    {
        if (redisStorage_->removePayload(sessionId))
        {
            return;
        }
        redisHealthy_ = false;
    }

    enqueuePendingOp(std::move(op));
}

void HybridSessionStorage::setRedisHealthy(bool healthy)
{
    redisHealthy_ = healthy;
}

bool HybridSessionStorage::isRedisHealthy() const
{
    return redisHealthy_.load();
}

bool HybridSessionStorage::flushPendingOps()
{
    if (!isRedisHealthy() || !redisStorage_ || !redisStorage_->isAvailable())
    {
        return false;
    }

    while (true)
    {
        PendingRedisOp op;
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            if (pendingSessionOps_.empty())
            {
                return true;
            }
            op = pendingSessionOps_.front();
        }

        std::string remotePayload;
        uint64_t remoteVersion = 0;
        if (redisStorage_->loadPayload(op.sessionId, remotePayload))
        {
            remoteVersion = extractPayloadVersion(remotePayload);
        }
        else if (!redisStorage_->isAvailable())
        {
            redisHealthy_ = false;
            return false;
        }

        bool ok = true;
        if (op.type == PendingRedisOpType::UpsertSession)
        {
            if (remoteVersion <= op.version)
            {
                ok = redisStorage_->savePayload(op.sessionId, op.payload, op.ttlSeconds);
            }
        }
        else if (remoteVersion <= op.version)
        {
            ok = redisStorage_->removePayload(op.sessionId);
        }

        if (!ok)
        {
            redisHealthy_ = false;
            return false;
        }

        std::lock_guard<std::mutex> lock(pendingMutex_);
        if (!pendingSessionOps_.empty() && pendingSessionOps_.front().sessionId == op.sessionId && pendingSessionOps_.front().version == op.version)
        {
            pendingSessionOps_.pop_front();
        }
    }
}

bool HybridSessionStorage::hasPendingOps() const
{
    std::lock_guard<std::mutex> lock(pendingMutex_);
    return !pendingSessionOps_.empty();
}

PendingRedisOp HybridSessionStorage::buildUpsertOp(std::shared_ptr<Session> session)
{
    PendingRedisOp op;
    op.type = PendingRedisOpType::UpsertSession;
    op.sessionId = session->getId();
    op.ttlSeconds = session->getMaxAge();
    op.version = nextVersion();
    op.payload = buildSessionPayload(session, op.version);
    rememberVersion(op.sessionId, op.version);
    return op;
}

PendingRedisOp HybridSessionStorage::buildDeleteOp(const std::string& sessionId)
{
    PendingRedisOp op;
    op.type = PendingRedisOpType::DeleteSession;
    op.sessionId = sessionId;
    op.version = nextVersion();
    rememberVersion(sessionId, op.version);
    return op;
}

void HybridSessionStorage::enqueuePendingOp(PendingRedisOp op)
{
    std::lock_guard<std::mutex> lock(pendingMutex_);
    pendingSessionOps_.erase(
        std::remove_if(pendingSessionOps_.begin(), pendingSessionOps_.end(),
            [&](const PendingRedisOp& item) { return item.sessionId == op.sessionId; }),
        pendingSessionOps_.end());
    pendingSessionOps_.push_back(std::move(op));
}

uint64_t HybridSessionStorage::nextVersion()
{
    return ++sessionVersionCounter_;
}

void HybridSessionStorage::rememberVersion(const std::string& sessionId, uint64_t version)
{
    std::lock_guard<std::mutex> lock(pendingMutex_);
    auto& current = sessionVersions_[sessionId];
    current = std::max(current, version);
    sessionVersionCounter_.store(std::max(sessionVersionCounter_.load(), version));
}

uint64_t HybridSessionStorage::getRememberedVersion(const std::string& sessionId) const
{
    std::lock_guard<std::mutex> lock(pendingMutex_);
    auto it = sessionVersions_.find(sessionId);
    return it == sessionVersions_.end() ? 0 : it->second;
}

} // namespace session
} // namespace http
