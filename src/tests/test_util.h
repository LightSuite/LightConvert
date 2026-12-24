#pragma once

#include <string>

void check(bool ok, const char* what, const char* file, int line, const std::string& detail = "");
#define CHECK(x) check((x), #x, __FILE__, __LINE__)
#define CHECK_MSG(x, detail) check((x), #x, __FILE__, __LINE__, (detail))

// Each file of tests has one of these. It runs by itself.
struct TestGroup {
    TestGroup(const char* name, void (*run)());
};
#define TEST_GROUP(name)                       \
    static void name();                        \
    static TestGroup name##_group(#name, name); \
    static void name()

// A new empty folder that disappears at the end of the tests.
std::wstring test_folder();
