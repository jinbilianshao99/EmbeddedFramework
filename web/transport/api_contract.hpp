// 职责：统一 API 的路径判定、分页上限和字段解析规则。这里只做纯校验，
// 不访问共享状态；预检与实际处理必须使用相同的路径和参数口径。
#pragma once

#include "detail.hpp"
#include <openssl/crypto.h>
#include <charconv>

namespace embfw::web::contract {
inline constexpr std::size_t page_bytes = 64 * 1024;
inline constexpr unsigned ttl = 600;
inline constexpr const char* receipts = "/api/v1/receipts/";

inline std::string get(const Fields& fields, const std::string& k) {
    auto it = fields.find(k);
    return it == fields.end() ? std::string{} : it->second;
}

inline bool opaque_id(const std::string& s) {
    return !s.empty() && s.size() <= 96 &&
           s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:-")
             == std::string::npos && s != "." && s != "..";
}

inline bool equal(const std::string& a, const std::string& b) {
    return a.size() == b.size() && !CRYPTO_memcmp(a.data(), b.data(), a.size());
}

inline bool number(const std::string& s, std::size_t& n) {
    auto r = std::from_chars(s.data(), s.data() + s.size(), n);
    return r.ec == std::errc{} && r.ptr == s.data() + s.size();
}
inline std::size_t limit(const Request& req) {
    std::size_t n = 50;
    if (req.query.count("limit") &&
        (!number(get(req.query, "limit"), n) || n == 0 || n > 50))
        throw Refusal(422, "invalid_limit", "limit");
    return n;
}

inline bool write_path(const Request& r) { return r.path == "/api/v1/config/commit"; }
inline bool receipt(const Request& r) { return r.path.rfind(receipts,0) == 0; }
} // namespace embfw::web::contract
