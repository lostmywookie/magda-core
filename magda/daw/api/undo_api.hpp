// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>

namespace juce {
class String;
}

namespace magda {

class UndoableCommand;

/// Abstract view onto UndoManager: agent code enqueues commands, the remote API also steps history.
class UndoApi {
  public:
    virtual ~UndoApi() = default;

    /**
     * @brief Execute a command and take ownership of it.
     *
     * Implementations must keep the command alive rather than destroying it.
     * Callers throughout MAGDA hold a raw pointer across this call to read what
     * the command allocated — `getCreatedTrackId`, `getCreatedClipId` — which is
     * only valid because `UndoManager` retains it on the undo stack or in the
     * open compound. A stub that drops the command turns every one of those
     * call sites into a use-after-free.
     */
    virtual void executeCommand(std::unique_ptr<UndoableCommand> command) = 0;

    /// Group every command enqueued until endCompound() into one undo step.
    /// Nestable; the outermost begin/end pair forms the step.
    virtual void beginCompound(const juce::String& description) = 0;
    virtual void endCompound() = 0;
    /// Undo everything the open compound holds; its endCompound() then records nothing.
    virtual void rollbackCompound() = 0;

    /// Step the shared history one entry back or forward; false when there is none.
    /// Never call inside an open compound: the step would be taken from under it.
    virtual bool undo() = 0;
    virtual bool redo() = 0;

    virtual bool canUndo() const = 0;
    virtual bool canRedo() const = 0;
    /// Name of the step undo()/redo() would take; empty when there is none.
    virtual juce::String undoDescription() const = 0;
    virtual juce::String redoDescription() const = 0;
};

}  // namespace magda
