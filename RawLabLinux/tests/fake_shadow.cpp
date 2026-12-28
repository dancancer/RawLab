#include <shadow.h>

#include <cstdlib>

// 预载进测试自己启动的 sshd。普通用户读不到 /etc/shadow，密码登录永远失败；
// 这里改用测试每次随机生成的密码的摘要，登录成功之后的路径才能用真实的 sshd 走通。
extern "C" spwd* getspnam(const char* name) {
    static spwd entry;
    entry = {const_cast<char*>(name), std::getenv("RAWLAB_TEST_SHADOW"), -1, -1, -1, -1, -1, -1, 0};
    return entry.sp_pwdp != nullptr ? &entry : nullptr;
}
