#include <cstdio>
#include <cstring>
#include <vector>

#include "files.h"
#include "test_util.h"

static int checks, failures;

void check(bool ok, const char* what, const char* file, int line, const std::string& detail)
{
    checks++;
    if (ok)
        return;
    failures++;
    printf("FAIL %s:%d %s %s\n", file, line, what, detail.c_str());
}

struct Group { const char* name; void (*run)(); };
static std::vector<Group>& groups()
{
    static std::vector<Group> all;
    return all;
}

TestGroup::TestGroup(const char* name, void (*run)()) { groups().push_back({name, run}); }

static std::vector<std::wstring> folders;

std::wstring test_folder()
{
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    folders.push_back(std::wstring(temp) + L"LightConvert-tests-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(folders.size()));
    make_folder(folders.back());
    return folders.back();
}

// With a name as argument it runs only the groups that contain it.
int main(int argc, char** argv)
{
    const ComThread com;
    for (const Group& g : groups())
        if (argc < 2 || strstr(g.name, argv[1]))
            g.run();
    for (const std::wstring& f : folders)
        remove_folder(f);
    if (failures) {
        printf("TEST_FAILED %d of %d checks\n", failures, checks);
        return 1;
    }
    printf("TEST_OK %d checks\n", checks);
    return 0;
}
