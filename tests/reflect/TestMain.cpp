// TestMain.cpp — 测试入口: 先引导反射注册表(排空静态注册队列并 resolve),
// 再运行全部注册用例并汇总退出码.

#include <infra/reflect/Reflect.hpp>

#include "TestHarness.hpp"

int main()
{
    infra::TypeRegistry::instance().bootstrap();
    return testkit::runAllTests();
}
