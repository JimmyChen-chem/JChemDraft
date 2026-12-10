// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChemGraph.hpp"
#include "PageGrid.hpp"
#include <deque>
#include <utility>

namespace xdc {

// Bounded memory-conscious undo/redo history covering both graph edits and page-grid changes.
// Automatically skips full graph snapshots when massive benchmark scenes (>25,000 atoms) are active
// so RAM stays strictly lean, while lightweight page-grid entries always record.
class UndoStack {
public:
    explicit UndoStack(size_t maxDepth = 48) : maxDepth_(maxDepth) {}

    void pushState(const ChemGraph& graph) {
        redo_.clear();
        if (graph.atoms().size() > 25000) {
            return;
        }
        Entry e;
        e.hasGraph = true;
        e.hasPages = false;
        e.graph = graph;
        undo_.push_back(std::move(e));
        trim();
    }

    void pushState(const ChemGraph& graph, const PageGrid& pages) {
        redo_.clear();
        if (graph.atoms().size() > 25000) {
            return;
        }
        Entry e;
        e.hasGraph = true;
        e.hasPages = true;
        e.graph = graph;
        e.pages = pages;
        undo_.push_back(std::move(e));
        trim();
    }

    void pushPageGridState(const PageGrid& pages) {
        redo_.clear();
        Entry e;
        e.hasGraph = false;
        e.hasPages = true;
        e.pages = pages;
        undo_.push_back(std::move(e));
        trim();
    }

    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }
    size_t undoDepth() const { return undo_.size(); }
    size_t redoDepth() const { return redo_.size(); }

    bool undo(ChemGraph& currentGraph, PageGrid* currentPages = nullptr) {
        if (undo_.empty()) return false;
        Entry prev = std::move(undo_.back());
        undo_.pop_back();

        Entry red;
        red.hasGraph = prev.hasGraph;
        red.hasPages = prev.hasPages && (currentPages != nullptr);
        if (red.hasGraph) red.graph = currentGraph;
        if (red.hasPages) red.pages = *currentPages;
        redo_.push_back(std::move(red));

        if (prev.hasGraph) {
            currentGraph = std::move(prev.graph);
            currentGraph.bumpRevision();
        }
        if (prev.hasPages && currentPages) {
            *currentPages = prev.pages;
        }
        return true;
    }

    bool redo(ChemGraph& currentGraph, PageGrid* currentPages = nullptr) {
        if (redo_.empty()) return false;
        Entry next = std::move(redo_.back());
        redo_.pop_back();

        Entry und;
        und.hasGraph = next.hasGraph;
        und.hasPages = next.hasPages && (currentPages != nullptr);
        if (und.hasGraph) und.graph = currentGraph;
        if (und.hasPages) und.pages = *currentPages;
        undo_.push_back(std::move(und));

        if (next.hasGraph) {
            currentGraph = std::move(next.graph);
            currentGraph.bumpRevision();
        }
        if (next.hasPages && currentPages) {
            *currentPages = next.pages;
        }
        return true;
    }

    void clear() {
        undo_.clear();
        redo_.clear();
    }

private:
    struct Entry {
        bool hasGraph = true;
        bool hasPages = false;
        ChemGraph graph;
        PageGrid pages;
    };

    void trim() {
        while (undo_.size() > maxDepth_) {
            undo_.pop_front();
        }
    }

    size_t maxDepth_ = 48;
    std::deque<Entry> undo_;
    std::deque<Entry> redo_;
};

} // namespace xdc
