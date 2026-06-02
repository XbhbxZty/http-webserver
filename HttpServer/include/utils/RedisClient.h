#pragma once

#include <memory>
#include <mutex>
#include <string>

namespace http
{

class RedisClient
{
public:
    RedisClient(const std::string& host, int port, const std::string& password = std::string());
    ~RedisClient();

    bool connect();
    bool reconnect();
    bool isConnected() const;
    bool ping();

    bool setEx(const std::string& key, int ttlSeconds, const std::string& value);
    bool get(const std::string& key, std::string& value);
    bool del(const std::string& key);
    bool expire(const std::string& key, int ttlSeconds);

    std::string getLastError() const;

private:
    void disconnect();
    void setLastError(const std::string& error);
    void clearLastError();

private:
    std::string host_;
    int         port_;
    std::string password_;
    mutable std::mutex errorMutex_;
    std::string lastError_;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace http

