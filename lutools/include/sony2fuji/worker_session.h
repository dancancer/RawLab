#pragma once

struct sony2fuji_session;

namespace sony2fuji {

// Configures a long-lived CLI/MCP worker session so repeated Final/File renders
// against the same source retain decoded RAW and GPU caches across commands.
void workerSessionRetainCachesAcrossExactRender(sony2fuji_session* handle, bool enabled);

}  // namespace sony2fuji
