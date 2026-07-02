import glob
import json
import os
import time
from pathlib import Path

import unreal


TARGET_MAP = "/Engine/Maps/Templates/Template_Default"
TARGET_MAP_OBJECT = "/Engine/Maps/Templates/Template_Default.Template_Default"
BACKGROUND_MAP = "/Engine/Maps/Templates/OpenWorld"

TEST_PACKAGE = "/Game/AIMediaTests"
SEQUENCE_NAME = "LS_AIMediaRenderTest"
STILL_WORKFLOW_NAME = "WF_AIMediaRenderStill_Test"
SEQUENCE_WORKFLOW_NAME = "WF_AIMediaRenderSequence_Test"

OUTPUT_RESOLUTION = unreal.IntPoint(640, 360)
FRAME_RATE = unreal.FrameRate(24, 1)
SEQUENCE_FRAME_COUNT = 5
WORKFLOW_TIMEOUT_SECONDS = 300.0

SUMMARY_PATH = Path(unreal.Paths.project_saved_dir()) / "AIMedia" / "RenderTestSummary.json"


STATE = {
    "tick_handle": None,
    "queue": [],
    "queue_index": -1,
    "current": None,
    "summary": {
        "success": False,
        "started_at": time.strftime("%Y-%m-%d %H:%M:%S"),
        "target_map": TARGET_MAP_OBJECT,
        "background_map_during_render": BACKGROUND_MAP,
        "results": [],
        "errors": [],
    },
}


def log(message: str) -> None:
    unreal.log(f"[AIMediaSmokeTest] {message}")


def log_error(message: str) -> None:
    unreal.log_error(f"[AIMediaSmokeTest] {message}")


def to_enum_name(value) -> str:
    try:
        return value.name
    except Exception:
        return str(value)


def save_summary() -> None:
    SUMMARY_PATH.parent.mkdir(parents=True, exist_ok=True)
    with SUMMARY_PATH.open("w", encoding="utf-8") as fp:
        json.dump(STATE["summary"], fp, indent=2, ensure_ascii=False)
    log(f"Summary written to {SUMMARY_PATH}")


def request_editor_exit() -> None:
    try:
        if STATE["tick_handle"] is not None:
            unreal.unregister_slate_post_tick_callback(STATE["tick_handle"])
            STATE["tick_handle"] = None
    except Exception:
        pass

    try:
        unreal.EditorPythonScripting.set_keep_python_script_alive(False)
    except Exception:
        pass

    try:
        editor_subsystem = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem)
        world = editor_subsystem.get_editor_world() if editor_subsystem else None
        unreal.SystemLibrary.execute_console_command(world, "QUIT_EDITOR")
    except Exception:
        pass


def finish(success: bool) -> None:
    STATE["summary"]["success"] = bool(success)
    STATE["summary"]["finished_at"] = time.strftime("%Y-%m-%d %H:%M:%S")
    save_summary()
    request_editor_exit()


def fail(message: str) -> None:
    log_error(message)
    STATE["summary"]["errors"].append(message)
    finish(False)


def delete_asset_if_exists(asset_subsystem: unreal.EditorAssetSubsystem, object_path: str) -> None:
    if asset_subsystem.does_asset_exist(object_path):
        asset_subsystem.delete_asset(object_path)


def collect_media_files(directory: str) -> list[str]:
    if not directory or not os.path.isdir(directory):
        return []

    patterns = ["**/*.png", "**/*.jpg", "**/*.jpeg", "**/*.exr"]
    files: list[str] = []
    for pattern in patterns:
        files.extend(glob.glob(os.path.join(directory, pattern), recursive=True))
    files = sorted(set(files))
    return files


def build_test_sequence(asset_tools: unreal.AssetTools, asset_subsystem: unreal.EditorAssetSubsystem) -> unreal.LevelSequence:
    log(f"Loading target map for sequence creation: {TARGET_MAP}")
    unreal.EditorLoadingAndSavingUtils.load_map(TARGET_MAP)

    delete_asset_if_exists(asset_subsystem, f"{TEST_PACKAGE}/{SEQUENCE_NAME}")
    sequence = asset_tools.create_asset(SEQUENCE_NAME, TEST_PACKAGE, unreal.LevelSequence, unreal.LevelSequenceFactoryNew())

    sequence.set_display_rate(FRAME_RATE)
    sequence.set_playback_start(0)
    sequence.set_playback_end(SEQUENCE_FRAME_COUNT)

    camera_location = unreal.Vector(-350.0, 0.0, 150.0)
    camera_rotation = unreal.Rotator(-10.0, 0.0, 0.0)
    camera_actor = unreal.EditorLevelLibrary.spawn_actor_from_class(unreal.CineCameraActor, camera_location, camera_rotation)
    camera_actor.get_cine_camera_component().set_editor_property("current_focal_length", 50.0)

    camera_binding = sequence.add_spawnable_from_instance(camera_actor)
    camera_cut_track = sequence.add_track(unreal.MovieSceneCameraCutTrack)
    camera_cut_section = camera_cut_track.add_section()
    camera_cut_section.set_start_frame(-1)
    camera_cut_section.set_end_frame(SEQUENCE_FRAME_COUNT)

    camera_binding_id = unreal.MovieSceneObjectBindingID()
    camera_binding_id.set_editor_property("Guid", camera_binding.get_id())
    camera_cut_section.set_editor_property("CameraBindingID", camera_binding_id)

    unreal.EditorLevelLibrary.destroy_actor(camera_actor)
    asset_subsystem.save_loaded_asset(sequence)
    log(f"Created test sequence: {sequence.get_path_name()}")
    return sequence


def configure_render_node(node, target_map_object_path: str, target_sequence, output_mode, start_frame: int, end_frame: int) -> None:
    settings = node.get_editor_property("render_settings")
    target_world = unreal.load_object(None, target_map_object_path)
    if target_world is None:
        raise RuntimeError(f"Failed to load target world while configuring node: {target_map_object_path}")
    settings.set_editor_property("target_level", target_world)
    settings.set_editor_property("target_sequence", target_sequence)
    settings.set_editor_property("render_preset", None)
    settings.set_editor_property("output_mode", output_mode)
    settings.set_editor_property("output_format", unreal.AIMediaImageFormat.PNG)
    settings.set_editor_property("override_resolution", True)
    settings.set_editor_property("output_resolution", OUTPUT_RESOLUTION)
    settings.set_editor_property("override_frame_range", True)
    settings.set_editor_property("custom_start_frame", start_frame)
    settings.set_editor_property("custom_end_frame", end_frame)
    settings.set_editor_property("file_name_format", "{sequence_name}/{frame_number}")
    node.set_editor_property("render_settings", settings)
    target_world = None


def build_workflow(
    asset_tools: unreal.AssetTools,
    asset_subsystem: unreal.EditorAssetSubsystem,
    asset_name: str,
    keep_node_class_name: str,
    target_map_object_path: str,
    target_sequence,
    output_mode,
    start_frame: int,
    end_frame: int,
) -> unreal.AIMediaWorkflowAsset:
    object_path = f"{TEST_PACKAGE}/{asset_name}"
    delete_asset_if_exists(asset_subsystem, object_path)

    workflow = asset_tools.create_asset(asset_name, TEST_PACKAGE, unreal.AIMediaWorkflowAsset, unreal.AIMediaWorkflowAssetFactory())
    for node in list(workflow.get_nodes()):
        if node.get_class().get_name() != keep_node_class_name:
            workflow.remove_node(node)

    nodes = workflow.get_nodes()
    if len(nodes) != 1:
        raise RuntimeError(f"{asset_name} expected exactly one node after pruning, got {len(nodes)}")

    configure_render_node(nodes[0], target_map_object_path, target_sequence, output_mode, start_frame, end_frame)
    asset_subsystem.save_loaded_asset(workflow)
    log(f"Created workflow: {workflow.get_path_name()} ({keep_node_class_name})")
    return workflow


def start_next_workflow() -> None:
    STATE["queue_index"] += 1
    if STATE["queue_index"] >= len(STATE["queue"]):
        finish(True)
        return

    name, workflow, expected_min_files = STATE["queue"][STATE["queue_index"]]
    STATE["current"] = {
        "name": name,
        "workflow": workflow,
        "expected_min_files": expected_min_files,
        "started_at": time.time(),
        "last_status_key": None,
    }

    log(f"Starting workflow '{name}': {workflow.get_path_name()}")
    unreal.AIMediaEditorBlueprintLibrary.execute_workflow_asset(workflow)


def poll_current_workflow() -> None:
    current = STATE["current"]
    if current is None:
        return

    workflow = current["workflow"]
    jobs = unreal.AIMediaEditorBlueprintLibrary.get_workflow_asset_jobs(workflow)
    running = unreal.AIMediaEditorBlueprintLibrary.is_workflow_asset_running(workflow)

    if time.time() - current["started_at"] > WORKFLOW_TIMEOUT_SECONDS:
        fail(f"Workflow '{current['name']}' timed out after {WORKFLOW_TIMEOUT_SECONDS:.0f}s.")
        return

    if jobs:
        job = jobs[0]
        status_key = (
            to_enum_name(job.status),
            int(job.progress_percent),
            job.current_stage,
            job.status_text,
            job.error_message,
        )
        if status_key != current["last_status_key"]:
            current["last_status_key"] = status_key
            log(
                f"{current['name']} -> status={to_enum_name(job.status)} "
                f"progress={job.progress_percent:.1f}% "
                f"stage='{job.current_stage}' text='{job.status_text}'"
            )

    if running:
        return

    if not jobs:
        return

    job = jobs[0]
    status_name = to_enum_name(job.status)
    result = {
        "workflow_name": current["name"],
        "workflow_asset": workflow.get_path_name(),
        "status": status_name,
        "progress_percent": float(job.progress_percent),
        "current_stage": job.current_stage,
        "status_text": job.status_text,
        "error_message": job.error_message,
        "output_path": job.output_path,
    }

    if job.status != unreal.AIMediaNodeExecutionStatus.SUCCEEDED:
        STATE["summary"]["results"].append(result)
        fail(f"Workflow '{current['name']}' finished with status {status_name}: {job.error_message}")
        return

    output_files = collect_media_files(job.output_path)
    result["output_files"] = output_files
    result["output_file_count"] = len(output_files)
    STATE["summary"]["results"].append(result)

    if len(output_files) < current["expected_min_files"]:
        fail(
            f"Workflow '{current['name']}' succeeded but produced only {len(output_files)} file(s), "
            f"expected at least {current['expected_min_files']}."
        )
        return

    log(f"Workflow '{current['name']}' completed with {len(output_files)} output file(s).")
    STATE["current"] = None
    start_next_workflow()


def on_tick(_dt: float) -> None:
    try:
        poll_current_workflow()
    except Exception as exc:
        fail(f"Unhandled tick exception: {exc}")


def main() -> None:
    asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
    asset_subsystem = unreal.get_editor_subsystem(unreal.EditorAssetSubsystem)
    level_editor = unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)

    sequence = build_test_sequence(asset_tools, asset_subsystem)

    still_workflow = build_workflow(
        asset_tools,
        asset_subsystem,
        STILL_WORKFLOW_NAME,
        "AIMediaRenderStillNode",
        TARGET_MAP_OBJECT,
        sequence,
        unreal.AIMediaRenderOutputMode.STILL_IMAGE,
        0,
        1,
    )

    sequence_workflow = build_workflow(
        asset_tools,
        asset_subsystem,
        SEQUENCE_WORKFLOW_NAME,
        "AIMediaRenderSequenceNode",
        TARGET_MAP_OBJECT,
        sequence,
        unreal.AIMediaRenderOutputMode.FRAME_SEQUENCE,
        0,
        SEQUENCE_FRAME_COUNT,
    )

    unreal.SystemLibrary.collect_garbage()
    log(f"Loading different map before render to validate background target-map render: {BACKGROUND_MAP}")
    level_editor.load_level(BACKGROUND_MAP)

    STATE["queue"] = [
        ("render_still", still_workflow, 1),
        ("render_sequence", sequence_workflow, 2),
    ]

    STATE["tick_handle"] = unreal.register_slate_post_tick_callback(on_tick)
    unreal.EditorPythonScripting.set_keep_python_script_alive(True)
    start_next_workflow()


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        fail(f"Startup failed: {exc}")
