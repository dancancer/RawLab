#pragma once

#include "domain/store/edit_store_sqlite.h"
#include "domain/store/edit_store_internal.h"
#include "domain/store/edit_store_sqlite_raii.h"

#include <functional>
#include <string>

namespace sony2fuji {
namespace store {

std::string allocateUniqueStoreUuid(
    const PresetCallbacks& callbacks,
    const std::function<bool(const std::string&)>& idExists,
    const char* errMsg);

} // namespace store
} // namespace sony2fuji
