# AIMedia Mac/Win Porting

## Goal

Keep one plugin codebase and make `AIMedia` work on both macOS and Windows.

Do not split the plugin into separate Mac and Win versions.

## Branch workflow

Use a single feature branch for the porting work.

Recommended branch naming:

- `codex/<feature-name>`

Recommended loop for every change:

1. Make a small change on Mac.
2. Verify `BuildPlugin` on Mac.
3. Push the branch.
4. Pull the branch on Windows.
5. Verify compile and the targeted workflow on Windows.
6. Record the result in the matrix below.

Do not maintain separate Mac/Win plugin versions.

## Collaboration rules

- Mac and Win share the same node definitions, graph schema rules, and asset format
- Any platform fix should prefer platform-aware branching inside the same codepath, not duplicate classes or separate plugin folders
- Before pushing, changes made on Mac should at minimum compile on Mac
- After pulling on Win, the same branch should be verified again on Windows before calling the change cross-platform complete
- When updating docs or behavior rules, update the shared docs first so both platforms follow the same contract

## Verification matrix

| Item | Mac | Win | Notes |
|---|---|---|---|
| Build Runtime | Pass | Not Tested | |
| Build Editor | Pass | Not Tested | |
| Open Project | Pass | Not Tested | Editor opens on macOS with plugin loaded |
| Open Workflow Asset | Not Tested | Not Tested | |
| Render Still | Pass | Not Tested | Covered by realtime refresh automation using `Render Still` |
| Render Sequence | Pass | Not Tested | `AIMedia.Editor.Render.SequenceCompletes` passes on macOS |
| Preview Image | Not Tested | Not Tested | |
| Preview Sequence | Pass | Not Tested | Covered by render/media automation preview refresh assertions |
| Preview Video | Pass | Not Tested | Covered by media encode/decode automation preview refresh assertions |
| Compare | Not Tested | Not Tested | |
| Encode Video | Pass | Not Tested | `AIMedia.Editor.MediaIO.EncodeDecodeCompletes` passes on macOS |
| Decode Video | Pass | Not Tested | `AIMedia.Editor.MediaIO.EncodeDecodeCompletes` passes on macOS |
| Comfy Submit | Not Tested | Not Tested | |
| Comfy Fetch | Not Tested | Not Tested | |

## Current status

### 2026-07-02

- Fixed UE 5.8 Slate widget registration for custom widgets:
  - `SAIMediaPreviewViewport`
  - `SAIMediaCompareViewport`
  - `SAIMediaCompareThumbnail`
  - `SAIMediaGraphNode`
- Fixed incomplete refresh notification type usage in editor widget headers.
- Verified `BuildPlugin -TargetPlatforms=Mac` succeeds with UE 5.8 on macOS.
- Verified the Unreal Editor project opens on macOS and loads `AIMediaRuntime` and `AIMediaEditor`.
- Moved FFmpeg executable discovery to platform-aware helpers:
  - Windows keeps `.exe` / `where.exe`
  - macOS and Unix use `ffmpeg` / `ffprobe` and `which`
- Removed the `.exe`-only file picker restriction from `FFmpegExecutable` settings.
- Reworked automation tests to use project-local `Saved/Automation/...` assets instead of hard-coded Windows drive paths.
- Fixed external FFmpeg process startup so stdout/stderr pipes are actually created and captured on failure.
- Normalized FFmpeg executable discovery so macOS shell wrappers/symlinks resolve to the real executable before `CreateProc`.
- Normalized project-relative directory resolution to always emit absolute paths before handing them to FFmpeg.
- Installed local `ffmpeg` and `ffprobe` wrappers at:
  - `/Users/chenzhigang/.local/bin/ffmpeg`
  - `/Users/chenzhigang/.local/bin/ffprobe`
- Verified command-level smoke test:
  - `ffmpeg -version`
  - `ffprobe -version`
  - generated a 1-second H.264 MP4 and read it back with `ffprobe`
- Wrote the Mac project user setting so `AIMedia` points at `/Users/chenzhigang/.local/bin/ffmpeg`.
- Verified macOS automation tests pass:
  - `AIMedia.Editor.Render.RefreshesRealtimeNodes`
  - `AIMedia.Editor.Render.SequenceCompletes`
  - `AIMedia.Editor.MediaIO.EncodeDecodeCompletes`
- Kept the Movie Render Queue TSR override on macOS so sequence renders no longer hit the previous runtime shader precache ensure.
- Observed residual `LogMac: Unable to statfs(...)` warnings during MRQ sequence renders. These come from UE 5.8 MRQ disk-space checks against unresolved tokenized paths and are currently benign engine-side warnings, not plugin failures.

### 2026-07-03

- Updated shared plugin conventions in `Plugins/AIMedia/README.md`
- Confirmed the project continues to follow a single-codebase strategy for Mac and Win
- Current shared behavior rules now include:
  - progress bars only show while nodes are executing
  - preview windows must be reopenable and brought back to front from node double-click
  - image generation source pins reject non-image inputs at connection time
  - image generation and snapshot node interaction rules are shared across both platforms

## Next steps

1. Pull the same branch on Windows and verify compile plus project open.
2. Run the same three automation tests on Windows:
   - `AIMedia.Editor.Render.RefreshesRealtimeNodes`
   - `AIMedia.Editor.Render.SequenceCompletes`
   - `AIMedia.Editor.MediaIO.EncodeDecodeCompletes`
3. Validate `Compare`, workflow asset editing, `Image Generation`, and `Snapshot Frame` in a manual UI pass on both platforms.
