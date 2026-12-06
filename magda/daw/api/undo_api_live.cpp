// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "undo_api_live.hpp"

#include "../core/UndoManager.hpp"

namespace magda {

void UndoApiLive::executeCommand(std::unique_ptr<UndoableCommand> command) {
    UndoManager::getInstance().executeCommand(std::move(command));
}

void UndoApiLive::beginCompound(const juce::String& description) {
    UndoManager::getInstance().beginCompoundOperation(description);
}

void UndoApiLive::endCompound() {
    UndoManager::getInstance().endCompoundOperation();
}

void UndoApiLive::rollbackCompound() {
    UndoManager::getInstance().rollbackCompoundOperation();
}

bool UndoApiLive::undo() {
    return UndoManager::getInstance().undo();
}

bool UndoApiLive::redo() {
    return UndoManager::getInstance().redo();
}

bool UndoApiLive::canUndo() const {
    return UndoManager::getInstance().canUndo();
}

bool UndoApiLive::canRedo() const {
    return UndoManager::getInstance().canRedo();
}

juce::String UndoApiLive::undoDescription() const {
    return UndoManager::getInstance().getUndoDescription();
}

juce::String UndoApiLive::redoDescription() const {
    return UndoManager::getInstance().getRedoDescription();
}

}  // namespace magda
