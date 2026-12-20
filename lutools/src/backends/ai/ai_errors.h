#pragma once
#include "sony2fuji/common.h"
#include <stdexcept>

namespace sony2fuji::ai {
class ModelContractError : public std::logic_error {
public:
    using std::logic_error::logic_error;
};
class DecodeError : public std::runtime_error {
public:
    DecodeError(ErrorCode code, const char* message) : std::runtime_error(message), code(code) {}
    const ErrorCode code;
};
}
