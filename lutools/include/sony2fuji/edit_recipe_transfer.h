#pragma once

#include "nlohmann/json.hpp"
#include "sony2fuji/edit_recipe.h"

#include <string>

namespace sony2fuji {

// Converts a validated EditRecipe (SDR or HDR) into a canonical v1/v2
// adjustment-transfer JSON payload. CLI-safe public header.
nlohmann::json recipeToTransferPayload(const EditRecipe& recipe);
std::string recipeToTransferPayloadJson(const EditRecipe& recipe);

} // namespace sony2fuji
