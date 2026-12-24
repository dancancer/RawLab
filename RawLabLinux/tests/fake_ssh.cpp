// 顶替系统 ssh 的小程序：认得 SonySshTunnel 用到的参数，按同目录 <程序名>.conf 的脚本行事，
// 把收到的参数、环境和密码记到 <程序名>.log，由测试检查密码没有走别的渠道。
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <termios.h>
#include <unistd.h>

#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <thread>
#include <vector>

extern char** environ;

namespace {

std::map<std::string, std::string> readConfig(const std::string& path) {
    std::map<std::string, std::string> config;
    std::ifstream file(path);
    for (std::string line; std::getline(file, line);) {
        const size_t equals = line.find('=');
        if (equals != std::string::npos) config[line.substr(0, equals)] = line.substr(equals + 1);
    }
    return config;
}

std::string askPassword(const std::string& prompt) {
    const int tty = 0;
    termios settings{};
    ::tcgetattr(tty, &settings);
    termios silent = settings;
    silent.c_lflag &= ~static_cast<tcflag_t>(ECHO);
    ::tcsetattr(tty, TCSAFLUSH, &silent);  // 与 OpenSSH 一样，先丢掉提示之前收到的输入
    std::cerr << prompt << std::flush;
    std::string password;
    std::getline(std::cin, password);
    std::cerr << "\n";
    ::tcsetattr(tty, TCSAFLUSH, &settings);
    return password;
}

void pump(int from, int to) {
    char buffer[65536];
    ssize_t count = 0;
    while ((count = ::read(from, buffer, sizeof(buffer))) > 0) {
        for (ssize_t sent = 0; sent < count;) {
            const ssize_t n = ::write(to, buffer + sent, static_cast<size_t>(count - sent));
            if (n <= 0) return;
            sent += n;
        }
    }
    ::shutdown(to, SHUT_WR);
    ::shutdown(from, SHUT_RD);
}

[[noreturn]] void forward(const std::string& path, uint16_t port) {
    const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un local{};
    local.sun_family = AF_UNIX;
    std::strncpy(local.sun_path, path.c_str(), sizeof(local.sun_path) - 1);
    ::bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local));
    ::listen(listener, 8);
    for (;;) {
        const int client = ::accept(listener, nullptr, nullptr);
        if (client < 0) ::_exit(1);
        const int camera = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in remote{};
        remote.sin_family = AF_INET;
        remote.sin_port = htons(port);
        remote.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::connect(camera, reinterpret_cast<sockaddr*>(&remote), sizeof(remote)) != 0) {
            ::close(client);
            continue;
        }
        std::thread(pump, client, camera).detach();
        std::thread(pump, camera, client).detach();
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::string self = argv[0];
    auto config = readConfig(self + ".conf");
    std::ofstream log(self + ".log", std::ios::app);
    std::map<std::string, std::string> options;
    std::string user, tunnel, host = argv[argc - 1];
    log << "run";
    for (int i = 1; i < argc; ++i) {
        log << ' ' << argv[i];
        const std::string flag = argv[i], value = i + 1 < argc ? argv[i + 1] : "";
        if (flag == "-o") options[value.substr(0, value.find('='))] = value.substr(value.find('=') + 1);
        if (flag == "-l") user = value;
        if (flag == "-L") tunnel = value;
    }
    log << '\n';
    for (char** variable = environ; *variable != nullptr; ++variable) log << "env " << *variable << '\n';
    log.flush();

    if (config["reachable"] == "no") {
        std::cerr << "ssh: connect to host " << host << " port 22: Connection refused\n";
        return 255;
    }
    const std::string knownHosts = options["UserKnownHostsFile"];
    if (options["StrictHostKeyChecking"] == "accept-new") {
        std::ofstream(knownHosts) << host << ' ' << config["key"] << '\n';
        std::cerr << user << '@' << host << ": Permission denied (keyboard-interactive,password).\n";
        return 255;
    }
    std::string known;
    std::getline(std::ifstream(knownHosts) >> std::ws, known);
    const std::string offered = config.count("loginKey") != 0 ? config["loginKey"] : config["key"];
    if (known != host + ' ' + offered) {
        std::cerr << "Host key verification failed.\n";
        return 255;
    }
    std::vector<std::string> prompts{"(" + user + "@" + host + ") Password: "};
    if (config["prompts"] == "2") prompts.push_back(user + "@" + host + "'s password: ");
    bool accepted = false;
    for (const std::string& prompt : prompts) {
        const std::string password = askPassword(prompt);
        log << "password " << password << '\n' << std::flush;
        accepted = user == config["user"] && password == config["password"];
        if (accepted) break;
    }
    if (!accepted) {
        std::cerr << user << '@' << host << ": Permission denied (keyboard-interactive,password).\n";
        return 255;
    }
    forward(tunnel.substr(0, tunnel.find(":localhost:")), static_cast<uint16_t>(std::stoi(config["cameraPort"])));
}
