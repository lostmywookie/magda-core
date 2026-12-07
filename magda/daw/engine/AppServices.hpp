// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/**
 * @file AppServices.hpp
 * @brief What the app brings up once, whichever engine renders (#2761).
 */

namespace magda::app_services {

/// Whether this run has no devices and no UI: asked for, or MAGDA_HEADLESS set.
bool isHeadless(bool asked);

/**
 * @brief Load the config and controller profiles, name device parameters, and hook
 *        project save and load.
 *
 * Runs once per process however many times it is called: the app calls it, and so does
 * each engine, so an engine a test builds on its own still has them.
 */
void bringUp();

/**
 * @brief What a session needs before anything is shown or served: the first project seeded
 *        from the config, the parameter aliases, the controllers and their bindings, the
 *        controller router with MIDI learn on it, and the autosave setting.
 *
 * The main view calls it before it builds a component; a windowless launch, which builds
 * none, calls it itself. Message thread.
 */
void bringUpSession();

}  // namespace magda::app_services
