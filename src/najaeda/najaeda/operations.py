# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

"""Python operations on native objects from :mod:`najaeda.naja`."""

from collections import Counter
from graphlib import CycleError, TopologicalSorter
import re
from typing import Optional, Union

from najaeda import naja


def _indexed_bit(name, lookup):
    match = re.fullmatch(r"(.+)\[(-?[0-9]+)\]", name, re.DOTALL)
    if match is None:
        return None
    bus = lookup(match[1])
    if not isinstance(bus, (naja.SNLBusNet, naja.SNLBusTerm)):
        return None
    try:
        index = int(match[2])
    except ValueError:
        return None
    low, high = sorted((bus.getMSB(), bus.getLSB()))
    if not low <= index <= high:
        return None
    if isinstance(bus, naja.SNLBusNet):
        return bus.getBit(index)
    return bus.getBusTermBit(index)


def get_bit_net(design: naja.SNLDesign, name: str) -> Optional[naja.SNLBitNet]:
    """Look up a scalar net or an indexed bus bit by name."""
    # A literal scalar name can itself contain brackets.
    net = design.getNet(name)
    if net is not None:
        return net if isinstance(net, naja.SNLBitNet) else None
    return _indexed_bit(name, design.getNet)


def get_bit_term(design: naja.SNLDesign, name: str) -> Optional[naja.SNLBitTerm]:
    """Look up a scalar term or an indexed bus bit by name."""
    term = design.getTerm(name)
    if term is not None:
        return term if isinstance(term, naja.SNLBitTerm) else None
    return _indexed_bit(name, design.getTerm)


def bit_name(bit: Union[naja.SNLBitNet, naja.SNLBitTerm]) -> str:
    """Return the local name of a scalar or the indexed name of a bus bit."""
    if isinstance(bit, (naja.SNLBusNetBit, naja.SNLBusTermBit)):
        return f"{bit.getName()}[{bit.getBit()}]"
    if isinstance(bit, (naja.SNLBitNet, naja.SNLBitTerm)):
        return bit.getName()
    raise TypeError("Expected a bit net or bit term")


def _resolve_path(top, path):
    names = path.split("/")
    if not all(names):
        raise ValueError("Expected a relative path with non-empty names")
    parent = naja.SNLPath()
    model = top
    for name in names[:-1]:
        instance = model.getInstance(name)
        if instance is None:
            return None
        parent = naja.SNLPath(parent, instance)
        model = instance.getModel()
    return parent, model, names[-1]


def get_instance_by_path(
    top: naja.SNLDesign, path: str
) -> Optional[tuple[naja.SNLPath, naja.SNLInstance]]:
    """Return the full occurrence path and instance, or None if missing."""
    resolved = _resolve_path(top, path)
    if resolved is None:
        return None
    parent, model, name = resolved
    instance = model.getInstance(name)
    if instance is None:
        return None
    return naja.SNLPath(parent, instance), instance


def get_net_by_path(
    top: naja.SNLDesign, path: str
) -> Optional[tuple[naja.SNLPath, naja.SNLNet]]:
    """Return the containing instance path and net, or None if missing."""
    resolved = _resolve_path(top, path)
    if resolved is None:
        return None
    parent, model, name = resolved
    net = model.getNet(name)
    if net is None:
        net = _indexed_bit(name, model.getNet)
    if net is None:
        return None
    return parent, net


def get_design(
    library: naja.NLLibrary, name: str, *, case_insensitive: bool = True
) -> Optional[naja.SNLDesign]:
    """Look up a design in one library, requiring a unique ASCII case match."""
    if case_insensitive:
        return library.getSNLDesignCaseInsensitive(name)
    return library.getSNLDesign(name)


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
