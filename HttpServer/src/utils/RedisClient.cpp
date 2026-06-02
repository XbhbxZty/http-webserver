#include "../include/utils/RedisClient.h"

#include <muduo/base/Logging.h>

#ifdef HTTP_SERVER_HAS_HIREDIS
#include <hiredis/hiredis.h>
#endif

namespace http
{

struct RedisClient::Impl
{
#ifdef HTTP_SERVER_HAS_HIREDIS
    redisContext* context = nullptr;
#endif
};

RedisClient::RedisClient(const std::string& host, int port, const std::string& password)
    : host_(host)
    , port_(port)
    , password_(password)
    , impl_(std::make_unique<Impl>())
{}

RedisClient::~RedisClient()
{
    disconnect();
}

bool RedisClient::connect()
{
#ifdef HTTP_SERVER_HAS_HIREDIS
    disconnect();

    impl_->context = redisConnect(host_.c_str(), port_);
    if (impl_->context == nullptr)
    {
        setLastError("redisConnect returned null");
        LOG_ERROR << getLastError();
        return false;
    }

    if (impl_->context->err)
    {
        setLastError(std::string("Redis connect failed: ") + impl_->context->errstr);
        LOG_ERROR << getLastError();
        disconnect();
        return false;
    }

    if (!password_.empty())
    {
        redisReply* authReply = static_cast<redisReply*>(redisCommand(impl_->context, "AUTH %s", password_.c_str()));
        if (authReply == nullptr)
        {
            setLastError("Redis AUTH failed: empty reply");
            LOG_ERROR << getLastError();
            disconnect();
            return false;
        }

        bool ok = authReply->type == REDIS_REPLY_STATUS && std::string(authReply->str ? authReply->str : "") == "OK";
        freeReplyObject(authReply);
        if (!ok)
        {
            setLastError("Redis AUTH rejected");
            LOG_ERROR << getLastError();
            disconnect();
            return false;
        }
    }

    if (!ping())
    {
        return false;
    }

    clearLastError();
    return true;
#else
    setLastError("Redis support disabled because hiredis is unavailable at build time");
    LOG_WARN << getLastError();
    return false;
#endif
}

bool RedisClient::reconnect()
{
    return connect();
}

bool RedisClient::isConnected() const
{
#ifdef HTTP_SERVER_HAS_HIREDIS
    return impl_->context != nullptr && impl_->context->err == 0;
#else
    return false;
#endif
}

bool RedisClient::ping()
{
#ifdef HTTP_SERVER_HAS_HIREDIS
    if (!isConnected())
    {
        setLastError("Redis PING skipped because connection is unavailable");
        return false;
    }

    redisReply* reply = static_cast<redisReply*>(redisCommand(impl_->context, "PING"));
    if (reply == nullptr)
    {
        setLastError("Redis PING failed");
        LOG_ERROR << getLastError();
        disconnect();
        return false;
    }

    bool ok = reply->type == REDIS_REPLY_STATUS && std::string(reply->str ? reply->str : "") == "PONG";
    freeReplyObject(reply);
    if (!ok)
    {
        setLastError("Redis PING returned a non-PONG response");
        return false;
    }

    clearLastError();
    return true;
#else
    return false;
#endif
}

bool RedisClient::setEx(const std::string& key, int ttlSeconds, const std::string& value)
{
#ifdef HTTP_SERVER_HAS_HIREDIS
    if (!isConnected())
    {
        setLastError("Redis SETEX skipped because connection is unavailable");
        return false;
    }

    redisReply* reply = static_cast<redisReply*>(redisCommand(impl_->context,
        "SETEX %b %d %b", key.data(), key.size(), ttlSeconds, value.data(), value.size()));
    if (reply == nullptr)
    {
        setLastError(std::string("Redis SETEX failed for key: ") + key);
        LOG_ERROR << getLastError();
        disconnect();
        return false;
    }

    bool ok = reply->type == REDIS_REPLY_STATUS && std::string(reply->str ? reply->str : "") == "OK";
    freeReplyObject(reply);
    if (!ok)
    {
        setLastError(std::string("Redis SETEX returned a non-OK response for key: ") + key);
        return false;
    }

    clearLastError();
    return true;
#else
    return false;
#endif
}

bool RedisClient::get(const std::string& key, std::string& value)
{
#ifdef HTTP_SERVER_HAS_HIREDIS
    if (!isConnected())
    {
        setLastError("Redis GET skipped because connection is unavailable");
        return false;
    }

    redisReply* reply = static_cast<redisReply*>(redisCommand(impl_->context, "GET %b", key.data(), key.size()));
    if (reply == nullptr)
    {
        setLastError(std::string("Redis GET failed for key: ") + key);
        LOG_ERROR << getLastError();
        disconnect();
        return false;
    }

    bool found = false;
    if (reply->type == REDIS_REPLY_STRING)
    {
        value.assign(reply->str, reply->len);
        found = true;
        clearLastError();
    }
    else if (reply->type == REDIS_REPLY_NIL)
    {
        value.clear();
        clearLastError();
    }
    else
    {
        setLastError(std::string("Redis GET returned an unexpected reply type for key: ") + key);
    }
    freeReplyObject(reply);
    return found;
#else
    return false;
#endif
}

bool RedisClient::del(const std::string& key)
{
#ifdef HTTP_SERVER_HAS_HIREDIS
    if (!isConnected())
    {
        setLastError("Redis DEL skipped because connection is unavailable");
        return false;
    }

    redisReply* reply = static_cast<redisReply*>(redisCommand(impl_->context, "DEL %b", key.data(), key.size()));
    if (reply == nullptr)
    {
        setLastError(std::string("Redis DEL failed for key: ") + key);
        LOG_ERROR << getLastError();
        disconnect();
        return false;
    }

    bool ok = reply->type == REDIS_REPLY_INTEGER;
    freeReplyObject(reply);
    if (!ok)
    {
        setLastError(std::string("Redis DEL returned an unexpected reply type for key: ") + key);
        return false;
    }

    clearLastError();
    return true;
#else
    return false;
#endif
}

bool RedisClient::expire(const std::string& key, int ttlSeconds)
{
#ifdef HTTP_SERVER_HAS_HIREDIS
    if (!isConnected())
    {
        setLastError("Redis EXPIRE skipped because connection is unavailable");
        return false;
    }

    redisReply* reply = static_cast<redisReply*>(redisCommand(impl_->context, "EXPIRE %b %d", key.data(), key.size(), ttlSeconds));
    if (reply == nullptr)
    {
        setLastError(std::string("Redis EXPIRE failed for key: ") + key);
        LOG_ERROR << getLastError();
        disconnect();
        return false;
    }

    bool ok = reply->type == REDIS_REPLY_INTEGER && reply->integer == 1;
    freeReplyObject(reply);
    if (!ok)
    {
        setLastError(std::string("Redis EXPIRE returned a non-success response for key: ") + key);
        return false;
    }

    clearLastError();
    return true;
#else
    return false;
#endif
}

std::string RedisClient::getLastError() const
{
    std::lock_guard<std::mutex> lock(errorMutex_);
    return lastError_;
}

void RedisClient::disconnect()
{
#ifdef HTTP_SERVER_HAS_HIREDIS
    if (impl_->context != nullptr)
    {
        redisFree(impl_->context);
        impl_->context = nullptr;
    }
#endif
}

void RedisClient::setLastError(const std::string& error)
{
    std::lock_guard<std::mutex> lock(errorMutex_);
    lastError_ = error;
}

void RedisClient::clearLastError()
{
    std::lock_guard<std::mutex> lock(errorMutex_);
    lastError_.clear();
}

} // namespace http

