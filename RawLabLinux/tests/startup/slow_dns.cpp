#include <QCoreApplication>

#include <netdb.h>
#include <unistd.h>

// 预载进测试启动的 RawLab，代替系统的域名解析：查询期间让应用退出，30 秒后才报告失败，像断网时那样。
// 主循环还没开始时 quit() 不起作用，所以反复调用。
extern "C" int getaddrinfo(const char*, const char*, const addrinfo*, addrinfo**) {
    for (int i = 0; i < 300; ++i) {
        QCoreApplication::quit();
        ::usleep(100000);
    }
    return EAI_AGAIN;
}
