#pragma once

#include "vision.hpp"
#include <sqlite3.h>
#include <cmath>
#include <stdexcept>
#include <string_view>

namespace heritage {
inline void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}
inline void check(sqlite3* db, int rc) {
    if (rc != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
}
inline void exec(sqlite3* db, const char* sql) {
    check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}

class Statement {
public:
    Statement(sqlite3* db, const std::string& query) : db_(db) {
        check(db_, sqlite3_prepare_v2(db_, query.c_str(), -1, &stmt_, nullptr));
    }
    ~Statement() { sqlite3_finalize(stmt_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    void bind(int pos, const std::string& text) {
        check(db_, sqlite3_bind_text64(stmt_, pos, text.data(), text.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    }
    void bind(int pos, int n) { check(db_, sqlite3_bind_int(stmt_, pos, n)); }
    void blob(int pos,const void* buf,int n){ check(db_,sqlite3_bind_blob(stmt_,pos,buf,n,SQLITE_TRANSIENT)); }
    std::string bytes(int col) const {
        auto data=static_cast<const char*>(sqlite3_column_blob(stmt_,col));
        return data ? std::string(data,sqlite3_column_bytes(stmt_,col)) : std::string();
    }
    void bind(int pos, double x) { check(db_, sqlite3_bind_double(stmt_, pos, x)); }
    void null(int pos) { check(db_, sqlite3_bind_null(stmt_, pos)); }
    bool row() {
        int rc = sqlite3_step(stmt_);
        if (rc == SQLITE_ROW) return true;
        if (rc == SQLITE_DONE) return false;
        throw std::runtime_error(sqlite3_errmsg(db_));
    }
    void reset() {
        check(db_, sqlite3_reset(stmt_));
        check(db_, sqlite3_clear_bindings(stmt_));
    }
    void run() {
        require(!row(), "预期为写入语句");
        reset();
    }
    int type(int col) const { return sqlite3_column_type(stmt_, col); }
    bool numeric(int col) const { return type(col) == SQLITE_FLOAT || type(col) == SQLITE_INTEGER; }
    std::string str(int col) const {
        auto p = sqlite3_column_text(stmt_, col);
        if (!p) return {};
        return {reinterpret_cast<const char*>(p), static_cast<size_t>(sqlite3_column_bytes(stmt_, col))};
    }
    int integer(int col) const { return sqlite3_column_int(stmt_, col); }
    double real(int col) const { return sqlite3_column_double(stmt_, col); }
private:
    sqlite3* db_;
    sqlite3_stmt* stmt_ = nullptr;
};

}
