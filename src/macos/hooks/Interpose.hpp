#pragma once

namespace agp::hooks {

// Loads config, exports proxy environment variables for child processes
// (notably the Go language_server), and enables the interposition hooks.
void Initialize();

}  // namespace agp::hooks
