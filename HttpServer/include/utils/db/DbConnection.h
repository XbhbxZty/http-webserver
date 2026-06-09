#pragma once
#include <memory>
#include <string>
#include <mutex>
#include <cppconn/connection.h>
#include <cppconn/prepared_statement.h>
#include <cppconn/resultset.h>
#include <mysql_driver.h>
#include <mysql/mysql.h>
#include <muduo/base/Logging.h>
#include "DbException.h"

namespace http
{
namespace db
{

// RAII 包装器：保证 ResultSet 存活期间 DbConnection 不被归还连接池。
// MySQL Connector/C++ 1.x 默认使用 forward-only ResultSet，内部持有连接引用。
struct QueryResult
{
    std::unique_ptr<sql::ResultSet> resultSet;
    std::shared_ptr<class DbConnection> connection;  // 保持连接存活

    sql::ResultSet* operator->() const { return resultSet.get(); }
    sql::ResultSet& operator*()  const { return *resultSet; }
    explicit operator bool()     const { return resultSet != nullptr; }
};

class DbConnection
{
public:
    DbConnection(const std::string& host, 
                const std::string& user,
                const std::string& password,
                const std::string& database);
    ~DbConnection();

    // 禁止拷贝
    DbConnection(const DbConnection&) = delete;
    DbConnection& operator=(const DbConnection&) = delete;

    bool isValid();
    void reconnect();
    void cleanup();

    // executeQuery：返回 QueryResult，它同时持有 ResultSet 和 DbConnection，
    // 防止连接在 ResultSet 被消费前归还连接池导致 use-after-free。
    // MySQL Connector/C++ 1.x 默认使用 forward-only ResultSet，内部持有连接引用。
    template<typename... Args>
    QueryResult executeQuery(const std::string& sql,
                             std::shared_ptr<DbConnection> self,
                             Args&&... args)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        try
        {
            std::unique_ptr<sql::PreparedStatement> stmt(
                conn_->prepareStatement(sql)
            );
            bindParams(stmt.get(), 1, std::forward<Args>(args)...);
            std::unique_ptr<sql::ResultSet> result(stmt->executeQuery());
            // PreparedStatement 由 unique_ptr 自动销毁，其析构函数发送
            // COM_STMT_CLOSE 到 MySQL 服务端释放 prepared statement 资源
            return QueryResult{std::move(result), std::move(self)};
        }
        catch (const sql::SQLException& e)
        {
            LOG_ERROR << "Query failed: " << e.what() << ", SQL: " << sql;
            throw DbException(e.what());
        }
    }

    template<typename... Args>
    int executeUpdate(const std::string& sql, Args&&... args)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        try
        {
            std::unique_ptr<sql::PreparedStatement> stmt(
                conn_->prepareStatement(sql)
            );
            bindParams(stmt.get(), 1, std::forward<Args>(args)...);
            int result = stmt->executeUpdate();
            // PreparedStatement 析构时自动释放服务端资源
            return result;
        }
        catch (const sql::SQLException& e)
        {
            LOG_ERROR << "Update failed: " << e.what() << ", SQL: " << sql;
            throw DbException(e.what());
        }
    }

    bool ping();  // 检测连接是否有效的方法
private:
     // 辅助函数：递归终止条件
    void bindParams(sql::PreparedStatement*, int) {}
    
    // 辅助函数：绑定参数
    template<typename T, typename... Args>
    void bindParams(sql::PreparedStatement* stmt, int index, 
                   T&& value, Args&&... args) 
    {
        stmt->setString(index, std::to_string(std::forward<T>(value)));
        bindParams(stmt, index + 1, std::forward<Args>(args)...);
    }
    
    // 特化 string 类型的参数绑定
    template<typename... Args>
    void bindParams(sql::PreparedStatement* stmt, int index, 
                   const std::string& value, Args&&... args) 
    {
        stmt->setString(index, value);
        bindParams(stmt, index + 1, std::forward<Args>(args)...);
    }

private:
    std::shared_ptr<sql::Connection> conn_;
    std::string                      host_;
    std::string                      user_;
    std::string                      password_;
    std::string                      database_;
    std::mutex                       mutex_;
};

} // namespace db
} // namespace http