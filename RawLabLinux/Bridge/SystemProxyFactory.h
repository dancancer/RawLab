#pragma once

#include <QNetworkProxyFactory>

namespace rawlab {

// 与 Mac / Windows 一致地遵守系统代理；Linux 上来自 https_proxy、no_proxy 等环境变量。
// 有些发行版的 Qt 会在这里同步执行代理脚本，所以只能用在后台线程的 QNetworkAccessManager 上。
class SystemProxyFactory final : public QNetworkProxyFactory {
public:
    QList<QNetworkProxy> queryProxy(const QNetworkProxyQuery& query) override { return systemProxyForQuery(query); }
};

}  // namespace rawlab
