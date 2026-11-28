#pragma once

#include <cstdlib>
#include <iostream>
#include <string>

namespace rhi_test {

inline int g_passed = 0;
inline int g_failed = 0;

inline void Check(bool cond, const char* expr, const char* file, int line) {
    if (!cond) {
        std::cerr << "[FAIL] " << file << ":" << line << " -> " << expr << "\n";
        ++g_failed;
    } else {
        ++g_passed;
    }
}

#define RHI_EXPECT(expr) ::rhi_test::Check(static_cast<bool>(expr), #expr, __FILE__, __LINE__)
#define RHI_EXPECT_EQ(a, b) RHI_EXPECT((a) == (b))
#define RHI_EXPECT_OK(res) RHI_EXPECT((res).ok())
#define RHI_EXPECT_ERR(res, errCode) RHI_EXPECT((res).code == (errCode))

inline int Summary(const char* suiteName) {
    std::cout << "[" << suiteName << "] passed=" << g_passed << " failed=" << g_failed << "\n";
    return (g_failed == 0) ? 0 : 1;
}

}  // namespace rhi_test
