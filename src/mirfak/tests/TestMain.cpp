// TestMain.cpp — MirfakTests 统一入口(仅单元测试, 复用 tests/TestFramework.h)。

#include "TestFramework.h"

#include <cstdio>

namespace
{
    void printUsage()
    {
        std::printf(
            "usage: MirfakTests [options]\n"
            "  options: --filter=<substr> --seed=<n> --repeat=<n> --list-tests --out-dir=<path>\n");
    }

    int runTests(int Argc, char** Argv)
    {
        const auto Options = PictorTest::parseOptions(Argc, Argv);
        if (!Options)
        {
            printUsage();
            return 2;
        }
        return PictorTest::runAll(*Options);
    }
} // namespace

int main(int Argc, char** Argv)
{
    return runTests(Argc - 1, Argv + 1);
}
