#pragma once

#include <QtTest/QtTest>

#include "Tether/CameraTetherSession.h"
#include "fake_camera_transport.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QPointer>
#include <QTemporaryDir>

using namespace rawlab;
using namespace std::chrono_literals;

inline QByteArray payload(char seed, int size = 300000) {
    QByteArray bytes(size, seed);
    for (int i = 0; i < size; i += 997) bytes[i] = static_cast<char>(i / 997 + seed);
    return bytes;
}

inline QByteArray jpeg() {
    QImage image(64, 48, QImage::Format_RGB32);
    image.fill(Qt::darkGreen);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    image.save(&buffer, "JPEG");
    return bytes;
}

inline QByteArray readFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

inline CameraTetherSession::Timing quick() {
    CameraTetherSession::Timing timing;
    timing.eventPoll = 10ms;
    timing.shutterTimeout = 300ms;
    timing.lastShotGrace = 400ms;
    timing.partnerWait = 50ms;
    return timing;
}

// 一台假相机、一个会话和它发到 UI 线程的全部信号。
struct Rig : QObject {
    explicit Rig(CameraTetherSession::Timing timing = quick()) : timing_(timing) { start(); }

    void start() {
        camera->thread = {};
        session = std::make_unique<CameraTetherSession>(
            std::make_unique<FakeCameraTransport>(camera), CameraImportStore::Locations{root, metadata}, timing_);
        CameraTetherSession* s = session.get();
        connect(s, &CameraTetherSession::statusChanged, this, [this, live = QPointer(s)] {
            if (live) phases.push_back(live->status().phase);  // 排着队的信号可能在会话销毁之后才送到
        });
        connect(s, &CameraTetherSession::camerasFound, this, [this](const QVector<CameraPort>& found) { scans.push_back(found); });
        connect(s, &CameraTetherSession::cardListed, this, [this](const QVector<CardPhoto>& photos) { listings.push_back(photos); });
        connect(s, &CameraTetherSession::photoImported, this, [this](const ImportedOriginal& original) { imported.push_back(original); });
        connect(s, &CameraTetherSession::photoFailed, this, [this](const QString&, const CameraError& error) { failed.push_back(error.code); });
        connect(s, &CameraTetherSession::captureHeld, this, [this](const QString&, const CameraError& error) { held.push_back(error.code); });
        connect(s, &CameraTetherSession::connectFinished, this, [this] { ++connects; });
        connect(s, &CameraTetherSession::liveViewStopped, this, [this](const CameraError& error) { liveViewStops.push_back(error.code); });
        connect(s, &CameraTetherSession::importFinished, this, [this](const CameraImportSummary& summary) { summaries.push_back(summary); });
        connect(s, &CameraTetherSession::shutterFinished, this, [this](const CameraError& error) { shutters.push_back(error.code); });
        connect(s, &CameraTetherSession::operationFailed, this, [this](const CameraError& error) { rejected.push_back(error); });
        connect(s, &CameraTetherSession::liveViewFrameReady, this, [this] { ++frameSignals; });
        connect(s, &CameraTetherSession::recoveryFinished, this, [this](const CameraRecoveryReport& report) { recoveries.push_back(report); });
    }

    CameraPhase phase() const { return session->status().phase; }

    void connectCamera(CaptureTarget target = CaptureTarget::MemoryCard) {
        session->connectCamera({QStringLiteral("Sony ILCE-7M4"), QStringLiteral("usb:001,007")}, target);
        QTRY_COMPARE(phase(), CameraPhase::Ready);
    }
    QVector<CardPhoto> listCard() {
        const qsizetype before = listings.size();
        session->listCard();
        [&] { QTRY_COMPARE(listings.size(), before + 1); }();
        return listings.isEmpty() ? QVector<CardPhoto>() : listings.last();
    }
    // 保存位置变成一个普通文件，写盘一定失败，直到 unblockStorage()。
    void blockStorage() {
        QFile file(root);
        QVERIFY(file.open(QIODevice::WriteOnly));
    }
    void unblockStorage() { QVERIFY(QFile::remove(root)); }
    QStringList files() const {
        QStringList names;
        const QDir top(root);
        for (const QString& source : top.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) names += QDir(top.filePath(source)).entryList(QDir::Files);
        return names;
    }
    QStringList partials() const { return QDir(root + QStringLiteral("/.partial")).entryList(QDir::Files); }

    QTemporaryDir dir;
    QString root = dir.filePath(QStringLiteral("Imports"));
    QString metadata = dir.filePath(QStringLiteral("data"));
    std::shared_ptr<FakeCamera> camera = std::make_shared<FakeCamera>();
    CameraTetherSession::Timing timing_;
    QVector<CameraPhase> phases;
    QVector<QVector<CameraPort>> scans;
    QVector<QVector<CardPhoto>> listings;
    QVector<ImportedOriginal> imported;
    QVector<CameraErrorCode> failed, held, shutters, liveViewStops;
    QVector<CameraImportSummary> summaries;
    QVector<CameraError> rejected;
    QVector<CameraRecoveryReport> recoveries;
    int frameSignals = 0, connects = 0;
    std::unique_ptr<CameraTetherSession> session;  // 先于其余成员析构
};
