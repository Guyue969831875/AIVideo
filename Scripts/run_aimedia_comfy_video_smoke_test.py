import json
import os
import sys
import time
from pathlib import Path

import unreal


TARGET_MAP = "/Engine/Maps/Templates/Template_Default"
TARGET_MAP_OBJECT = "/Engine/Maps/Templates/Template_Default.Template_Default"

TEST_PACKAGE = "/Game/AIMediaTests"
SEQUENCE_NAME = "LS_AIMediaComfyRenderTest"
WORKFLOW_NAME = "WF_AIMediaComfyVideo_Test"

OUTPUT_RESOLUTION = unreal.IntPoint(640, 360)
FRAME_RATE = unreal.FrameRate(12, 1)
SEQUENCE_FRAME_COUNT = 5
WORKFLOW_TIMEOUT_SECONDS = 1800.0

COMFY_WORKFLOW_JSON = str(Path(unreal.Paths.project_dir()) / "docs" / "comfy" / "shot-01-ltx23-local-i2v.api.json")
COMFY_INPUT_OVERRIDE_PATH = "320:324.inputs.image"
COMFY_RESULT_SUBFOLDER = "video"
COMFY_BASE_URL = os.environ.get("AIMEDIA_COMFY_URL", "http://127.0.0.1:8188")
COMFY_ROOT = Path(os.environ.get("AIMEDIA_COMFY_ROOT", str(Path.home() / "Documents" / "ComfyUI")))
COMFY_OUTPUT_DIRECTORY = os.environ.get("AIMEDIA_COMFY_OUTPUT_DIR", str(COMFY_ROOT / "output"))
COMFY_INPUT_DIRECTORY = os.environ.get("AIMEDIA_COMFY_INPUT_DIR", str(COMFY_ROOT / "input"))
MAC_UNSUPPORTED_MARKER = "Unsupported Comfy workflow on macOS:"

SUMMARY_PATH = Path(unreal.Paths.project_saved_dir()) / "AIMedia" / "ComfyVideoSmokeSummary.json"


STATE = {
    "tick_handle": None,
    "workflow": None,
    "nodes": {},
    "started_at": 0.0,
    "last_status": None,
    "summary": {
        "success": False,
        "started_at": time.strftime("%Y-%m-%d %H:%M:%S"),
        "target_map": TARGET_MAP_OBJECT,
        "comfy_workflow_json": COMFY_WORKFLOW_JSON,
        "errors": [],
    },
}


def log(message: str) -> None:
    unreal.log(f"[AIMediaComfySmoke] {message}")


def log_error(message: str) -> None:
    unreal.log_error(f"[AIMediaComfySmoke] {message}")


def to_enum_name(value) -> str:
    try:
        return value.name
    except Exception:
        return str(value)


def get_node_title(node) -> str:
    if node is None:
        return "<none>"
    try:
        return str(node.get_node_title())
    except Exception:
        pass
    try:
        return node.get_name()
    except Exception:
        return str(node)


def describe_workflow(workflow) -> None:
    nodes = list(workflow.get_nodes())
    log(f"Workflow contains {len(nodes)} nodes")
    for node in nodes:
        pin_descriptions = []
        for pin in getattr(node, "pins", []):
            direction = str(getattr(pin, "direction", ""))
            linked = []
            for linked_pin in getattr(pin, "linked_to", []):
                linked_node = linked_pin.get_owning_node() if linked_pin else None
                linked.append(f"{get_node_title(linked_node)}.{linked_pin.pin_name if linked_pin else '?'}")
            pin_descriptions.append(f"{direction}:{pin.pin_name}->{linked}")
        log(f"Node {get_node_title(node)} [{node.get_class().get_name()}] {pin_descriptions}")


def save_summary() -> None:
    SUMMARY_PATH.parent.mkdir(parents=True, exist_ok=True)
    with SUMMARY_PATH.open("w", encoding="utf-8") as fp:
        json.dump(STATE["summary"], fp, indent=2, ensure_ascii=False)
    log(f"Summary written to {SUMMARY_PATH}")


def set_first_editor_property(obj, property_names, value) -> bool:
    for property_name in property_names:
        try:
            obj.set_editor_property(property_name, value)
            return True
        except Exception:
            continue
    return False


def get_aimedia_editor_settings():
    try:
        return unreal.get_default_object(unreal.AIMediaEditorSettings)
    except Exception:
        pass

    try:
        settings_class = unreal.load_class(None, "/Script/AIMediaRuntime.AIMediaEditorSettings")
        if settings_class is not None:
            return unreal.get_default_object(settings_class)
    except Exception:
        pass

    return None


def configure_editor_settings() -> None:
    settings = get_aimedia_editor_settings()

    if settings is None:
        log("AIMediaEditorSettings default object is unavailable")
        return

    url_for_settings = COMFY_BASE_URL
    if url_for_settings == "http://127.0.0.1:8188":
        url_for_settings = "127.0.0.1:8188"

    set_first_editor_property(settings, ("comfy_ui_base_url", "ComfyUIBaseUrl"), url_for_settings)

    output_dir = Path(COMFY_OUTPUT_DIRECTORY)
    if output_dir.is_dir():
        set_first_editor_property(
            settings,
            ("comfy_output_directory", "ComfyOutputDirectory"),
            unreal.DirectoryPath(path=str(output_dir)),
        )

    input_dir = Path(COMFY_INPUT_DIRECTORY)
    if input_dir.is_dir():
        set_first_editor_property(
            settings,
            ("comfy_input_directory", "ComfyInputDirectory"),
            unreal.DirectoryPath(path=str(input_dir)),
        )

    try:
        settings.save_config()
    except Exception:
        pass

    log(
        "Configured AIMedia settings: "
        f"url={url_for_settings} "
        f"input={input_dir} "
        f"output={output_dir}"
    )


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


def is_expected_mac_compatibility_failure(message: str) -> bool:
    return sys.platform == "darwin" and MAC_UNSUPPORTED_MARKER in (message or "")


def delete_asset_if_exists(asset_subsystem: unreal.EditorAssetSubsystem, object_path: str) -> None:
    if asset_subsystem.does_asset_exist(object_path):
        asset_subsystem.delete_asset(object_path)


def add_workflow_node(workflow: unreal.AIMediaWorkflowAsset, node_class, x: int, y: int, template_name: str = ""):
    if template_name:
        node = workflow.add_node(node_class, x, y, template_name)
    else:
        node = workflow.add_node(node_class, x, y)
    if node is None:
        raise RuntimeError(f"Failed to add workflow node: {node_class}")
    return node


def connect_pins_by_name(workflow, from_node, from_pin_name: str, to_node, to_pin_name: str) -> bool:
    return workflow.connect_nodes_by_name(from_node, from_pin_name, to_node, to_pin_name)


def configure_render_node(node, target_map_object_path: str, target_sequence) -> None:
    settings = node.get_editor_property("render_settings")
    target_world = unreal.load_object(None, target_map_object_path)
    if target_world is None:
        raise RuntimeError(f"Failed to load target world: {target_map_object_path}")

    settings.set_editor_property("target_level", target_world)
    settings.set_editor_property("target_sequence", target_sequence)
    settings.set_editor_property("render_preset", None)
    settings.set_editor_property("output_mode", unreal.AIMediaRenderOutputMode.FRAME_SEQUENCE)
    settings.set_editor_property("output_format", unreal.AIMediaImageFormat.PNG)
    settings.set_editor_property("override_resolution", True)
    settings.set_editor_property("output_resolution", OUTPUT_RESOLUTION)
    settings.set_editor_property("override_frame_range", True)
    settings.set_editor_property("custom_start_frame", 0)
    settings.set_editor_property("custom_end_frame", SEQUENCE_FRAME_COUNT)
    settings.set_editor_property("file_name_format", "{sequence_name}/{frame_number}")
    node.set_editor_property("render_settings", settings)


def configure_encode_node(node) -> None:
    node.set_editor_property("operation", unreal.AIMediaMediaIOOperation.ENCODE_VIDEO)
    node.set_editor_property("target_directory", unreal.DirectoryPath(path="Saved/AIMedia/ComfySmoke/Encoded"))
    node.set_editor_property("output_file_name", "comfy_source")

    encode_settings = node.get_editor_property("video_encode_settings")
    encode_settings.set_editor_property("container_format", unreal.AIMediaVideoContainerFormat.MP4)
    encode_settings.set_editor_property("video_codec", unreal.AIMediaVideoCodec.H264)
    encode_settings.set_editor_property("frame_rate", FRAME_RATE.numerator)
    node.set_editor_property("video_encode_settings", encode_settings)


def configure_decode_node(node) -> None:
    node.set_editor_property("operation", unreal.AIMediaMediaIOOperation.DECODE_VIDEO)
    node.set_editor_property("target_directory", unreal.DirectoryPath(path="Saved/AIMedia/ComfySmoke/Decoded"))


def configure_preview_node(node) -> None:
    node.set_editor_property("operation", unreal.AIMediaMediaIOOperation.PREVIEW_MEDIA)


def configure_load_workflow_node(node) -> None:
    node.set_editor_property("operation", unreal.AIMediaComfyOperation.LOAD_WORKFLOW)
    node.set_editor_property("workflow_json_file", unreal.FilePath(file_path=COMFY_WORKFLOW_JSON))


def configure_submit_node(node) -> None:
    node.set_editor_property("operation", unreal.AIMediaComfyOperation.SUBMIT_JOB)
    node.set_editor_property("input_media_override_path", COMFY_INPUT_OVERRIDE_PATH)
    for property_name in ("b_copy_input_media_to_comfy_input_directory", "copy_input_media_to_comfy_input_directory", "bCopyInputMediaToComfyInputDirectory"):
        try:
            node.set_editor_property(property_name, True)
            break
        except Exception:
            continue
    for property_name in ("b_inject_absolute_input_path", "inject_absolute_input_path", "bInjectAbsoluteInputPath"):
        try:
            node.set_editor_property(property_name, False)
            break
        except Exception:
            continue


def configure_fetch_node(node) -> None:
    node.set_editor_property("operation", unreal.AIMediaComfyOperation.FETCH_RESULT)
    node.set_editor_property("result_subfolder", COMFY_RESULT_SUBFOLDER)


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


def build_workflow(asset_tools: unreal.AssetTools, asset_subsystem: unreal.EditorAssetSubsystem, target_sequence) -> unreal.AIMediaWorkflowAsset:
    object_path = f"{TEST_PACKAGE}/{WORKFLOW_NAME}"
    delete_asset_if_exists(asset_subsystem, object_path)

    workflow = asset_tools.create_asset(WORKFLOW_NAME, TEST_PACKAGE, unreal.AIMediaWorkflowAsset, unreal.AIMediaWorkflowAssetFactory())
    for node in list(workflow.get_nodes()):
        workflow.remove_node(node)

    render_node = add_workflow_node(workflow, unreal.AIMediaRenderSequenceNode, -700, 0)
    encode_node = add_workflow_node(workflow, unreal.AIMediaMediaIONode, -420, 0, "EncodeVideo")
    decode_node = add_workflow_node(workflow, unreal.AIMediaMediaIONode, -140, 0, "DecodeVideo")
    load_node = add_workflow_node(workflow, unreal.AIMediaComfyNode, -420, 220, "LoadWorkflow")
    submit_node = add_workflow_node(workflow, unreal.AIMediaComfyNode, 140, 0, "SubmitJob")
    fetch_node = add_workflow_node(workflow, unreal.AIMediaComfyNode, 420, 0, "FetchResult")
    preview_node = add_workflow_node(workflow, unreal.AIMediaMediaIONode, 700, 0, "PreviewMedia")

    configure_render_node(render_node, TARGET_MAP_OBJECT, target_sequence)
    configure_encode_node(encode_node)
    configure_decode_node(decode_node)
    configure_load_workflow_node(load_node)
    configure_submit_node(submit_node)
    configure_fetch_node(fetch_node)
    configure_preview_node(preview_node)

    assert connect_pins_by_name(workflow, render_node, "Frames", encode_node, "Frames")
    assert connect_pins_by_name(workflow, encode_node, "Video", decode_node, "Video")
    assert connect_pins_by_name(workflow, load_node, "Workflow", submit_node, "Workflow")
    assert connect_pins_by_name(workflow, decode_node, "Frames", submit_node, "Source")
    assert connect_pins_by_name(workflow, submit_node, "Job", fetch_node, "Job")
    assert connect_pins_by_name(workflow, fetch_node, "Result", preview_node, "Source")

    asset_subsystem.save_loaded_asset(workflow)
    log(f"Created workflow: {workflow.get_path_name()}")

    STATE["nodes"] = {
        "render": render_node,
        "encode": encode_node,
        "decode": decode_node,
        "load": load_node,
        "submit": submit_node,
        "fetch": fetch_node,
        "preview": preview_node,
    }
    return workflow


def get_progress_info(node):
    try:
        return node.get_editor_property("progress_info")
    except Exception:
        return None


def resolve_result_video_path(jobs) -> str:
    for node_name in ("fetch", "preview"):
        progress_info = get_progress_info(STATE["nodes"].get(node_name))
        if progress_info is None:
            continue
        preview_file_path = getattr(progress_info, "preview_file_path", "")
        if preview_file_path and preview_file_path.lower().endswith(".mp4") and os.path.isfile(preview_file_path):
            return preview_file_path

    return ""


def poll_workflow(delta_seconds: float) -> None:
    workflow = STATE["workflow"]
    if workflow is None:
        return

    if time.time() - STATE["started_at"] > WORKFLOW_TIMEOUT_SECONDS:
        fail(f"Workflow timed out after {WORKFLOW_TIMEOUT_SECONDS:.0f}s.")
        return

    jobs = unreal.AIMediaEditorBlueprintLibrary.get_workflow_asset_jobs(workflow)
    running = unreal.AIMediaEditorBlueprintLibrary.is_workflow_asset_running(workflow)

    status_lines = []
    for job in jobs:
        status_lines.append(
            f"{to_enum_name(job.status)}|{int(job.progress_percent)}|{job.current_stage}|{job.status_text}|{job.error_message}"
        )
    status_key = "\n".join(status_lines)
    if status_key != STATE["last_status"]:
        STATE["last_status"] = status_key
        for line in status_lines:
            log(line)

    if running:
        return

    if not jobs:
        fail("Workflow finished without any jobs.")
        return

    failed_jobs = [job for job in jobs if to_enum_name(job.status).upper() == "FAILED"]
    if failed_jobs:
        failed_messages = [job.error_message or "unknown error" for job in failed_jobs]
        if failed_messages and all(is_expected_mac_compatibility_failure(message) for message in failed_messages):
            STATE["summary"]["expected_platform_limit"] = "macos_fp8_unsupported"
            STATE["summary"]["errors"] = failed_messages
            STATE["summary"]["jobs"] = [
                {
                    "status": to_enum_name(job.status),
                    "progress_percent": float(job.progress_percent),
                    "current_stage": job.current_stage,
                    "status_text": job.status_text,
                    "error_message": job.error_message,
                    "output_path": job.output_path,
                    "preview_file_path": job.preview_file_path,
                    "preview_poster_file_path": job.preview_poster_file_path,
                }
                for job in jobs
            ]
            log("Workflow correctly rejected an FP8 Comfy checkpoint on macOS.")
            finish(True)
            return

        fail("Workflow contains failed jobs: " + " | ".join(job.error_message or "unknown error" for job in failed_jobs))
        return

    result_video = resolve_result_video_path(jobs)
    if not result_video:
        executed_titles = [job.node_title for job in jobs]
        expected_titles = [get_node_title(node) for node in STATE["nodes"].values() if node is not None]
        missing_titles = [title for title in expected_titles if title not in executed_titles]
        STATE["summary"]["jobs_seen"] = [
            {
                "node_title": job.node_title,
                "status": to_enum_name(job.status),
                "current_stage": job.current_stage,
                "status_text": job.status_text,
                "error_message": job.error_message,
            }
            for job in jobs
        ]
        STATE["summary"]["expected_node_titles"] = expected_titles
        STATE["summary"]["missing_node_titles"] = missing_titles
        for key, node in STATE["nodes"].items():
            progress = get_progress_info(node)
            if progress is None:
                log(f"Node progress {key}: <none>")
                continue
            log(
                "Node progress "
                f"{key}: status={to_enum_name(getattr(progress, 'status', ''))} "
                f"stage={getattr(progress, 'current_stage', '')} "
                f"text={getattr(progress, 'status_text', '')} "
                f"error={getattr(progress, 'error_message', '')}"
            )
        fail("Workflow completed but did not produce a previewable mp4 result.")
        return

    fetch_progress = get_progress_info(STATE["nodes"]["fetch"])
    preview_progress = get_progress_info(STATE["nodes"]["preview"])

    STATE["summary"]["result_video"] = result_video
    STATE["summary"]["jobs"] = [
        {
            "status": to_enum_name(job.status),
            "progress_percent": float(job.progress_percent),
            "current_stage": job.current_stage,
            "status_text": job.status_text,
            "error_message": job.error_message,
            "output_path": job.output_path,
            "preview_file_path": job.preview_file_path,
            "preview_poster_file_path": job.preview_poster_file_path,
        }
        for job in jobs
    ]
    if fetch_progress is not None:
        STATE["summary"]["fetch_preview_file_path"] = getattr(fetch_progress, "preview_file_path", "")
        STATE["summary"]["fetch_preview_kind"] = to_enum_name(getattr(fetch_progress, "preview_kind", ""))
        STATE["summary"]["fetch_preview_poster_file_path"] = getattr(fetch_progress, "preview_poster_file_path", "")
    if preview_progress is not None:
        STATE["summary"]["preview_node_file_path"] = getattr(preview_progress, "preview_file_path", "")
        STATE["summary"]["preview_node_kind"] = to_enum_name(getattr(preview_progress, "preview_kind", ""))
        STATE["summary"]["preview_node_poster_file_path"] = getattr(preview_progress, "preview_poster_file_path", "")

    log(f"Workflow completed successfully with result: {result_video}")
    finish(True)


def main() -> None:
    try:
        unreal.EditorPythonScripting.set_keep_python_script_alive(True)
    except Exception:
        pass

    if not os.path.isfile(COMFY_WORKFLOW_JSON):
        fail(f"Comfy workflow JSON not found: {COMFY_WORKFLOW_JSON}")
        return

    configure_editor_settings()

    asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
    asset_subsystem = unreal.get_editor_subsystem(unreal.EditorAssetSubsystem)

    if asset_subsystem is None:
        fail("EditorAssetSubsystem is unavailable.")
        return

    try:
        sequence = build_test_sequence(asset_tools, asset_subsystem)
        workflow = build_workflow(asset_tools, asset_subsystem, sequence)
    except Exception as exc:
        fail(f"Failed to build smoke assets: {exc}")
        return

    STATE["workflow"] = workflow
    STATE["started_at"] = time.time()
    describe_workflow(workflow)
    log(f"Starting workflow: {workflow.get_path_name()}")
    unreal.AIMediaEditorBlueprintLibrary.execute_workflow_asset(workflow)
    STATE["tick_handle"] = unreal.register_slate_post_tick_callback(poll_workflow)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        fail(f"Startup failed: {exc}")
