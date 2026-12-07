// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>

#include "../daw/api/chat_api.hpp"
#include "../daw/core/Config.hpp"

/**
 * @file
 * @brief The AI settings as the Remote API reads and writes them.
 *
 * What Settings > AI does with its pages, as three functions over Config: read, change,
 * and load the embedded model. They live with the presets rather than with the API, which
 * is linked below this library. A key is written and never read back.
 */

namespace magda {

AiSettings readAiSettings(const Config& config);

/**
 * Checks the whole change before making any of it, so a refused change changes nothing.
 * Leaves saving to the caller. @return empty on success, else what is wrong.
 */
std::string applyAiSettings(Config& config, const AiSettingsPatch& patch);

/**
 * Loads the embedded model's file on a thread of its own, or lets the model go.
 * @return empty when the load was started (or the model let go), else why not.
 */
std::string setEmbeddedModelLoaded(const Config& config, bool loaded);

}  // namespace magda
