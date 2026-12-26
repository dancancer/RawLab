#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QVariantMap>

#include <cstdint>
#include <stdexcept>
#include <string>

namespace rawlab {

enum class AgentRpcErrorCode : int {
    InvalidRequest = -32600,
    MethodNotFound = -32601,
    InvalidParams = -32602,
    InternalError = -32603,
    WindowNotFound = -32004,
    UserRevoked = -32010,
    PermissionDenied = -32011,
    Unsupported = -32012,
    JumpConfirmationRequired = -32013,
    UserDeclinedJump = -32014,
    Busy = -32015
};

inline QString agentRpcReasonForCode(AgentRpcErrorCode code) {
    switch (code) {
        case AgentRpcErrorCode::InvalidRequest: return QStringLiteral("invalid_request");
        case AgentRpcErrorCode::MethodNotFound: return QStringLiteral("method_not_found");
        case AgentRpcErrorCode::InvalidParams: return QStringLiteral("invalid_params");
        case AgentRpcErrorCode::InternalError: return QStringLiteral("internal_error");
        case AgentRpcErrorCode::WindowNotFound: return QStringLiteral("window_not_found");
        case AgentRpcErrorCode::UserRevoked: return QStringLiteral("user_revoked");
        case AgentRpcErrorCode::PermissionDenied: return QStringLiteral("permission_denied");
        case AgentRpcErrorCode::Unsupported: return QStringLiteral("unsupported");
        case AgentRpcErrorCode::JumpConfirmationRequired: return QStringLiteral("jump_confirmation_required");
        case AgentRpcErrorCode::UserDeclinedJump: return QStringLiteral("user_declined_jump");
        case AgentRpcErrorCode::Busy: return QStringLiteral("busy");
    }
    return QStringLiteral("internal_error");
}

class AgentRpcException : public std::runtime_error {
public:
    AgentRpcException(
        AgentRpcErrorCode code,
        const QString& message,
        QJsonObject data = {},
        const QString& uiMessage = {}
    )
        : std::runtime_error(message.toStdString())
        , code_(code)
        , message_(message)
        , data_(std::move(data))
        , uiMessage_(uiMessage) {
        if (!data_.contains(QStringLiteral("reason"))) {
            data_.insert(QStringLiteral("reason"), agentRpcReasonForCode(code));
        }
    }

    AgentRpcErrorCode code() const noexcept { return code_; }
    const QString& qMessage() const noexcept { return message_; }
    // 给用户看的译文；message 是写给 Agent 的英文，没有译文时这里为空。
    const QString& uiMessage() const noexcept { return uiMessage_; }
    const QJsonObject& data() const noexcept { return data_; }

    QJsonObject toErrorObject(const QString& defaultWindowId = {}) const {
        QJsonObject outData = data_;
        if (!defaultWindowId.isEmpty() && !outData.contains(QStringLiteral("window_id"))) {
            outData.insert(QStringLiteral("window_id"), defaultWindowId);
        }
        QJsonObject err;
        err.insert(QStringLiteral("code"), static_cast<int>(code_));
        err.insert(QStringLiteral("message"), message_);
        err.insert(QStringLiteral("data"), outData);
        return err;
    }

private:
    AgentRpcErrorCode code_;
    QString message_;
    QJsonObject data_;
    QString uiMessage_;
};

struct AgentDiscoveryRecord {
    int version = 1;
    qint64 pid = 0;
    QString endpoint;
    QString token;
    QString windowId;
    QString activePhotoPath;
    bool hasActivePhotoPath = false;
    qint64 startedAtMs = 0;

    QJsonObject toJson() const {
        QJsonObject obj;
        obj.insert(QStringLiteral("version"), version);
        obj.insert(QStringLiteral("pid"), pid);
        obj.insert(QStringLiteral("endpoint"), endpoint);
        obj.insert(QStringLiteral("token"), token);
        obj.insert(QStringLiteral("window_id"), windowId);
        obj.insert(
            QStringLiteral("active_photo_path"),
            (hasActivePhotoPath && !activePhotoPath.isEmpty())
                ? QJsonValue(activePhotoPath)
                : QJsonValue(QJsonValue::Null)
        );
        obj.insert(QStringLiteral("started_at_ms"), startedAtMs);
        return obj;
    }
};

struct AgentStepEntry {
    int stepIndex = 0;
    QString title;
    QString detail;
    QString status;  // "completed" | "failed"
    QString sourceKind;
    QString timestampText;

    QVariantMap toVariantMap() const {
        QVariantMap m;
        m.insert(QStringLiteral("stepIndex"), stepIndex);
        m.insert(QStringLiteral("title"), title);
        m.insert(QStringLiteral("detail"), detail);
        m.insert(QStringLiteral("status"), status);
        m.insert(QStringLiteral("sourceKind"), sourceKind);
        m.insert(QStringLiteral("timestampText"), timestampText);
        return m;
    }
};

}  // namespace rawlab
