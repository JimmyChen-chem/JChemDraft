// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChemGraph.hpp"
#include <deque>

namespace xdc {

// Bounded memory-conscious undo/redo history.
// Automatically skips snapshots when massive benchmark scenes (>25,000 atoms) are active
// so RAM stays strictly lean.
class UndoStack {
public:
    explicit UndoStack(size_t maxDepth = 48) : maxDepth_(maxDepth) {}

    void pushState(const ChemGraph& graph) {
        redo_.clear();
        if (graph.atoms().size() > 25000) {
            return; // Guard RAM during 50k+ stress benchmarks
        }
        undo_.push_back(graph);
        if (undo_.size() > maxDepth_) {
            undo_.pop_front();
        }
    }

    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }
    size_t undoDepth() const { return undo_.size(); }
    size_t redoDepth() const { return redo_.size(); }

    bool undo(ChemGraph& currentGraph) {
        if (undo_.empty()) return false;
        redo_.push_back(currentGraph);
        currentGraph = std::move(undo_.back());
        undo_.pop_back();
        currentGraph.bumpRevision();
        return true;
    }

    bool redo(ChemGraph& currentGraph) {
        if (redo_.empty()) return false;
        undo_.push_back(currentGraph);
        currentGraph = std::move(redo_.back());
        redo_.pop_back();
        currentGraph.bumpRevision();
        return true;
    }

    void clear() {
        undo_.clear();
        redo_.clear();
    }

private:
    size_t maxDepth_ = 48;
    std::deque<ChemGraph> undo_;
    std::deque<ChemGraph> redo_;
};

} // namespace xdc
