#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <chrono>

namespace http
{
namespace session
{

class SessionManager;

class Session : public std::enable_shared_from_this<Session>//允许 Session 对象在自己的成员函数内部安全地获取指向自己的 std::shared_ptr
{
public:
    Session(const std::string& sessionId, SessionManager* sessionManager, int maxAge = 3600);

    const std::string& getId() const
    { return sessionId_; }

    bool isExpired() const;
    void refresh();

    void setManager(SessionManager* sessionManager)
    { sessionManager_ = sessionManager; }

    SessionManager* getManager() const
    { return sessionManager_; }

    void setMaxAge(int maxAge)
    { maxAge_ = maxAge; }

    int getMaxAge() const
    { return maxAge_; }

    const std::unordered_map<std::string, std::string>& getData() const
    { return data_; }

    void setData(std::unordered_map<std::string, std::string> data);

    void setValue(const std::string& key, const std::string& value);
    std::string getValue(const std::string& key) const;
    void remove(const std::string& key);
    void clear();

private:
    std::string                                  sessionId_;
    std::unordered_map<std::string, std::string> data_;
    std::chrono::system_clock::time_point        expiryTime_;
    int                                          maxAge_;
    SessionManager*                              sessionManager_;
};

} // namespace session
} // namespace http
