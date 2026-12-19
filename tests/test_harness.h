#pragma once

#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

namespace winxnu::test {

struct TestCase {
    const char* name;
    void (*fn)();
};

struct TestState {
    std::string current_name;
    int current_failures = 0;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

inline TestState& state() {
    static TestState s;
    return s;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        registry().push_back(TestCase{name, fn});
    }
};

struct RequireFailed : std::exception {
    const char* what() const noexcept override { return "REQUIRE assertion failed"; }
};

inline void record_failure(const char* file, int line, const char* expr, const char* detail = nullptr) {
    ++state().current_failures;
    if (detail != nullptr && detail[0] != '\0') {
        std::fprintf(stderr, "  [FAIL] %s:%d: %s (%s)\n", file, line, expr, detail);
    } else {
        std::fprintf(stderr, "  [FAIL] %s:%d: %s\n", file, line, expr);
    }
}

inline int run_all(int argc, const char* const* argv) {
    std::string_view filter;
    for (int i = 1; i < argc; ++i) {
        if (argv[i] == nullptr) {
            continue;
        }
        std::string_view arg(argv[i]);
        constexpr std::string_view kPrefix = "--filter=";
        if (arg.starts_with(kPrefix)) {
            filter = arg.substr(kPrefix.size());
        }
    }

    int ran = 0;
    int passed = 0;
    int failed = 0;
    const auto suite_start = std::chrono::steady_clock::now();

    for (const auto& tc : registry()) {
        if (!filter.empty() && std::string_view(tc.name).find(filter) == std::string_view::npos) {
            continue;
        }
        ++ran;
        state().current_name = tc.name;
        state().current_failures = 0;

        const auto t0 = std::chrono::steady_clock::now();
        try {
            tc.fn();
        } catch (const RequireFailed&) {
            // Already recorded.
        } catch (const std::exception& ex) {
            record_failure(__FILE__, __LINE__, "uncaught exception", ex.what());
        } catch (...) {
            record_failure(__FILE__, __LINE__, "uncaught unknown exception");
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

        if (state().current_failures == 0) {
            ++passed;
            std::printf("[PASS] %s (%.2f ms)\n", tc.name, ms);
        } else {
            ++failed;
            std::printf("[FAIL] %s (%d failure(s), %.2f ms)\n", tc.name, state().current_failures, ms);
        }
    }

    const auto suite_end = std::chrono::steady_clock::now();
    const double total_ms = std::chrono::duration<double, std::milli>(suite_end - suite_start).count();
    std::printf("Summary: %d ran, %d passed, %d failed (%.2f ms)\n", ran, passed, failed, total_ms);
    return failed == 0 ? 0 : 1;
}

} // namespace winxnu::test

#define WINXNU_TEST(test_name)                                                   \
    static void winxnu_test_fn_##test_name();                                    \
    static ::winxnu::test::Registrar winxnu_test_reg_##test_name(                \
        #test_name, &winxnu_test_fn_##test_name);                                \
    static void winxnu_test_fn_##test_name()

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            ::winxnu::test::record_failure(__FILE__, __LINE__, #cond);           \
        }                                                                        \
    } while (0)

#define REQUIRE(cond)                                                            \
    do {                                                                         \
        if (!(cond)) {                                                           \
            ::winxnu::test::record_failure(__FILE__, __LINE__, #cond);           \
            throw ::winxnu::test::RequireFailed{};                               \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        const auto& _wx_a = (a);                                                 \
        const auto& _wx_b = (b);                                                 \
        if (!(_wx_a == _wx_b)) {                                                 \
            ::winxnu::test::record_failure(__FILE__, __LINE__, #a " == " #b);    \
        }                                                                        \
    } while (0)

#define REQUIRE_EQ(a, b)                                                         \
    do {                                                                         \
        const auto& _wx_a = (a);                                                 \
        const auto& _wx_b = (b);                                                 \
        if (!(_wx_a == _wx_b)) {                                                 \
            ::winxnu::test::record_failure(__FILE__, __LINE__, #a " == " #b);    \
            throw ::winxnu::test::RequireFailed{};                               \
        }                                                                        \
    } while (0)

#ifndef WINXNU_TEST_NO_MAIN
int main(int argc, char** argv) {
    return ::winxnu::test::run_all(argc, argv);
}
#endif
