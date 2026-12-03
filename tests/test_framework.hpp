#pragma once

// Minimal, dependency-free test harness.
//
// A test is a plain function registered under its own name; run_all() runs every
// case whose name contains the filter substring and returns the failure count as
// the process exit code. A failed assertion is recorded and reported, it never
// aborts the whole run; REQUIRE only skips the rest of the current case.
//
// Header-only on purpose: every test translation unit links the same registry
// instance through Registry::instance(), so adding tests needs no build glue.

#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <type_traits>
#include <vector>

namespace ofd::test {

using TestFn = void (*)();

struct Case {
  const char* name;
  TestFn fn;
};

// Thrown by REQUIRE so the remainder of the current case is skipped.
class AbortTest {};

class Registry {
 public:
  static Registry& instance();

  void add(const char* name, TestFn fn);
  int run_all(const char* filter);

  void record_failure(const std::string& message, const char* file, int line);

 private:
  void begin_case();
  void end_case();

  std::vector<Case> cases_;
  int case_failures_ = 0;
  int total_failures_ = 0;
  int run_count_ = 0;
};

struct Registrar {
  Registrar(const char* name, TestFn fn) { Registry::instance().add(name, fn); }
};

inline Registry& Registry::instance() {
  static Registry registry;
  return registry;
}

inline void Registry::add(const char* name, TestFn fn) { cases_.push_back(Case{name, fn}); }

inline void Registry::begin_case() { case_failures_ = 0; }

inline void Registry::end_case() { total_failures_ += case_failures_; }

inline void Registry::record_failure(const std::string& message, const char* file, int line) {
  ++case_failures_;
  std::printf("  FAIL %s:%d: %s\n", file, line, message.c_str());
}

inline int Registry::run_all(const char* filter) {
  const bool filter_active = filter != nullptr && filter[0] != '\0';
  for (const Case& test_case : cases_) {
    if (filter_active && std::strstr(test_case.name, filter) == nullptr) {
      continue;
    }
    ++run_count_;
    begin_case();
    try {
      test_case.fn();
    } catch (const AbortTest&) {
      // REQUIRE already recorded the failure.
    } catch (const std::exception& error) {
      record_failure(std::string("unexpected exception: ") + error.what(), "<harness>", 0);
    } catch (...) {
      record_failure("unexpected non-standard exception", "<harness>", 0);
    }
    end_case();
    if (case_failures_ == 0) {
      std::printf("[  OK  ] %s\n", test_case.name);
    } else {
      std::printf("[ FAIL ] %s (%d failed checks)\n", test_case.name, case_failures_);
    }
  }
  std::printf("%d tests, %d failures\n", run_count_, total_failures_);
  return total_failures_ == 0 ? 0 : 1;
}

namespace detail {

inline std::string quoted(const char* text) {
  return text != nullptr ? std::string("\"") + text + '"' : std::string("nullptr");
}

// Renders a compared value for CHECK_EQ diagnostics. Types that cannot be
// rendered compactly fall back to a placeholder instead of failing to compile.
template <typename T>
std::string describe(const T& value) {
  using Decayed = std::decay_t<T>;
  if constexpr (std::is_same_v<Decayed, std::string>) {
    return quoted(value.c_str());
  } else if constexpr (std::is_same_v<Decayed, bool>) {
    return value ? "true" : "false";
  } else if constexpr (std::is_convertible_v<const T&, const char*>) {
    return quoted(value);
  } else if constexpr (std::is_integral_v<Decayed>) {
    char buffer[32];
    if constexpr (std::is_signed_v<Decayed>) {
      std::snprintf(buffer, sizeof buffer, "%lld", static_cast<long long>(value));
    } else {
      std::snprintf(buffer, sizeof buffer, "%llu", static_cast<unsigned long long>(value));
    }
    return buffer;
  } else if constexpr (std::is_floating_point_v<Decayed>) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%g", static_cast<double>(value));
    return buffer;
  } else {
    return "<value>";
  }
}

inline void check(bool passed, const char* expression, const char* file, int line) {
  if (!passed) {
    Registry::instance().record_failure(std::string("CHECK failed: ") + expression, file, line);
  }
}

inline void require(bool passed, const char* expression, const char* file, int line) {
  if (!passed) {
    Registry::instance().record_failure(std::string("REQUIRE failed: ") + expression, file, line);
    throw AbortTest{};
  }
}

template <typename Actual, typename Expected>
void check_eq(const Actual& actual, const Expected& expected, const char* expression,
              const char* file, int line) {
  if (!(actual == expected)) {
    Registry::instance().record_failure(std::string("CHECK_EQ failed: ") + expression +
                                            " (actual: " + describe(actual) +
                                            ", expected: " + describe(expected) + ")",
                                        file, line);
  }
}

}  // namespace detail
}  // namespace ofd::test

#define TEST(case_name)                                                              \
  static void case_name();                                                           \
  namespace {                                                                        \
  const ::ofd::test::Registrar ofd_test_registrar_##case_name(#case_name, &case_name); \
  }                                                                                  \
  static void case_name()

#define CHECK(expression) \
  ::ofd::test::detail::check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

#define REQUIRE(expression) \
  ::ofd::test::detail::require(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected) \
  ::ofd::test::detail::check_eq((actual), (expected), #actual " == " #expected, __FILE__, __LINE__)
