#include <QCommandLineParser>
#include <QGuiApplication>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQuickWindow>

#include <cstdio>

#include "sony2fuji_c.h"

int main(int argc, char* argv[]) {
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("RawLab"));

    QCommandLineParser parser;
    parser.addHelpOption();
    const QCommandLineOption smoke(QStringLiteral("smoke"),
                                   QStringLiteral("Save the first rendered frame to <png> and exit."),
                                   QStringLiteral("png"));
    parser.addOption(smoke);
    parser.process(app);

    // 版本号来自冻结头文件，再调一次库函数，确认运行时确实加载到了 libsony2fuji.so。
    std::printf("libsony2fuji request ABI v%u, status OK=\"%s\"\n", SONY2FUJI_REQUEST_VERSION,
                sony2fuji_status_message(SONY2FUJI_STATUS_OK));
    std::fflush(stdout);

    QQmlApplicationEngine engine;
    engine.loadFromModule("RawLabLinux", "Main");
    if (engine.rootObjects().isEmpty()) {
        return 1;
    }

    if (parser.isSet(smoke)) {
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        if (window == nullptr) {
            return 1;
        }
        // 只在冒烟退出前通过队列信号抓一帧存盘，避免 basic 渲染循环内重入；像素检查交给外部脚本。
        QObject::connect(
            window, &QQuickWindow::frameSwapped, window,
            [window, path = parser.value(smoke)] {
                const QImage frame = window->grabWindow();
                QCoreApplication::exit(!frame.isNull() && frame.save(path) ? 0 : 1);
            },
            static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::SingleShotConnection));
    }
    return QGuiApplication::exec();
}
