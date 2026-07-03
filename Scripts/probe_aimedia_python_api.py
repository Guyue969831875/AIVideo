import unreal


def dump(label, obj):
    unreal.log(f"PROBE {label} type={type(obj)}")
    try:
        unreal.log(f"PROBE {label} repr={obj}")
    except Exception:
        pass
    try:
        names = [name for name in dir(obj) if any(token in name.lower() for token in ("node", "graph", "pin", "change", "notify", "add", "remove"))]
        unreal.log(f"PROBE {label} names={names}")
    except Exception as exc:
        unreal.log(f"PROBE {label} dir_failed={exc}")


asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
asset_subsystem = unreal.get_editor_subsystem(unreal.EditorAssetSubsystem)
workflow = asset_tools.create_asset(
    "WF_AIMediaProbe",
    "/Game/AIMediaTests",
    unreal.AIMediaWorkflowAsset,
    unreal.AIMediaWorkflowAssetFactory(),
)
dump("workflow", workflow)
graph = workflow.get_editor_property("Graph")
dump("graph", graph)

node = unreal.new_object(unreal.AIMediaComfyNode, outer=graph)
dump("node_before", node)

for candidate in ("add_node", "AddNode", "append", "Append", "notify_graph_changed", "NotifyGraphChanged", "nodes"):
    unreal.log(f"PROBE graph.{candidate} exists={hasattr(graph, candidate)}")

for candidate in ("create_new_guid", "CreateNewGuid", "post_placed_new_node", "PostPlacedNewNode", "allocate_default_pins", "AllocateDefaultPins", "reconstruct_node", "ReconstructNode", "get_graph", "GetGraph"):
    unreal.log(f"PROBE node.{candidate} exists={hasattr(node, candidate)}")

try:
    graph_nodes = getattr(graph, "nodes", None)
    unreal.log(f"PROBE graph.nodes type={type(graph_nodes)} value={graph_nodes}")
except Exception as exc:
    unreal.log(f"PROBE graph.nodes failed={exc}")

try:
    graph_nodes_prop = graph.get_editor_property("Nodes")
    unreal.log(f"PROBE graph.Nodes prop type={type(graph_nodes_prop)} value={graph_nodes_prop}")
except Exception as exc:
    unreal.log(f"PROBE graph.Nodes prop failed={exc}")

try:
    workflow_nodes = workflow.get_nodes()
    unreal.log(f"PROBE workflow.get_nodes type={type(workflow_nodes)} value={workflow_nodes}")
except Exception as exc:
    unreal.log(f"PROBE workflow.get_nodes failed={exc}")

try:
    node_class = node.get_class()
    names = [name for name in dir(node_class) if "prop" in name.lower() or "field" in name.lower() or "editor" in name.lower()]
    unreal.log(f"PROBE node_class names={names}")
    for candidate in (
        "get_editor_property_names",
        "get_properties",
        "get_fields",
        "get_property_by_name",
        "get_name",
    ):
        unreal.log(f"PROBE node_class.{candidate} exists={hasattr(node_class, candidate)}")
        if hasattr(node_class, candidate):
            try:
                value = getattr(node_class, candidate)()
                unreal.log(f"PROBE node_class.{candidate} value={value}")
            except Exception as exc:
                unreal.log(f"PROBE node_class.{candidate} call_failed={exc}")
except Exception as exc:
    unreal.log(f"PROBE node_class failed={exc}")
