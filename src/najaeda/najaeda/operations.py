# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

"""Python operations on native objects from :mod:`najaeda.naja`."""

from collections import Counter
from graphlib import CycleError, TopologicalSorter

from najaeda import naja


def _model_id(model):
    return model.getDB().getID(), model.getLibrary().getID(), model.getID()


def count_leaf_instances(
    design: naja.SNLDesign, *, exclude_assigns: bool = True
) -> int:
    """Count descendant leaf occurrences, excluding assigns by default."""
    counts = count_leaf_instances_by_model(design, exclude_assigns=exclude_assigns)
    return sum(counts.values())


def count_leaf_instances_by_model(
    design: naja.SNLDesign, *, exclude_assigns: bool = True
) -> dict[tuple[int, int, int], int]:
    """Count descendant leaf occurrences by (database, library, design) ID.

    Primitives and black boxes are leaves. Assign primitives are excluded by
    default. The supplied design is the root and does not count as a leaf.
    Raise ValueError if the reachable model hierarchy is recursive.
    """
    if design.isLeaf():
        return {}

    root_id = _model_id(design)
    graph = TopologicalSorter()
    graph.add(root_id)
    pending = [(root_id, design)]
    discovered = {root_id}
    children = {}
    leaf_ids = []
    while pending:
        model_id, model = pending.pop()
        if model.isLeaf():
            if not (exclude_assigns and model.isAssign()):
                leaf_ids.append(model_id)
            continue

        child_counts = Counter()
        for instance in model.getInstances():
            child = instance.getModel()
            child_id = _model_id(child)
            child_counts[child_id] += 1
            if child_id not in discovered:
                discovered.add(child_id)
                pending.append((child_id, child))
        children[model_id] = child_counts
        for child_id in child_counts:
            graph.add(child_id, model_id)

    # Visit parents before children so shared models receive the contribution
    # from every parent before passing their occurrence count down.
    occurrences = Counter({root_id: 1})
    try:
        for model_id in graph.static_order():
            if model_id in children:
                for child_id, multiplicity in children[model_id].items():
                    occurrences[child_id] += occurrences[model_id] * multiplicity
    except CycleError as error:
        raise ValueError(
            "Leaf instance counting requires an acyclic design hierarchy"
        ) from error

    return {model_id: occurrences[model_id] for model_id in leaf_ids}
