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

## Windows SSH test environment

- Host IP: `192.168.10.93`
- SSH user: `guyue\\guyue1314`
- Project path: `E:\\UEProject\\AIVideo`
- UE path: `D:\\Program Files\\UE\\UE_5.8`
- SSH command:
  - `ssh -l "guyue\\guyue1314" 192.168.10.93`
- After login, switch project directory:
  - `cd /d E:\\UEProject\\AIVideo`
- Windows editor build command:
  - `"D:\\Program Files\\UE\\UE_5.8\\Engine\\Build\\BatchFiles\\Build.bat" AIVideoEditor Win64 Development -Project="E:/UEProject/AIVideo/AIVideo.uproject" -WaitMutex -NoHotReload`
- Windows commandlet open / automation command:
  - `"D:\\Program Files\\UE\\UE_5.8\\Engine\\Binaries\\Win64\\UnrealEditor-Cmd.exe" "E:/UEProject/AIVideo/AIVideo.uproject" -Unattended -NullRHI -NoSound -nop4 -NoAutoSDK -DDC-ForceMemoryCache -TestExit="Automation Test Queue Empty" -ExecCmds="Automation RunTests AIMedia.Editor.GraphSchema.CommonNodes+AIMedia.Editor.PreviewResolver.RealtimeChain+AIMedia.Editor.MediaIO.EncodeDecodeCompletes; Quit"`
- Credentials:
  - Store the password outside the repo and reuse it locally when reconnecting.
  - Because this is a LAN host, confirm the IP again if Windows switches networks or reassigns DHCP.

## Verification matrix

| Item | Mac | Win | Notes |
|---|---|---|---|
| Build Runtime | Pass | Not Tested | Runtime target still only covered by macOS build validation |
| Build Editor | Pass | Pass | Editor target compiles on macOS and Windows |
| Open Project | Pass | Pass | Editor opens with plugin loaded on both platforms |
| Open Workflow Asset | Not Tested | Pass | Manual Windows smoke test reported no major issues |
| Render Still | Pass | Not Tested | Covered by realtime refresh automation using `Render Still` |
| Render Sequence | Pass | Not Tested | `AIMedia.Editor.Render.SequenceCompletes` passes on macOS |
| Preview Image | Not Tested | Not Tested | |
| Preview Sequence | Pass | Pass | Covered by preview/media automation assertions |
| Preview Video | Pass | Pass | Covered by media encode/decode automation preview refresh assertions |
| Compare | Not Tested | Not Tested | |
| Encode Video | Pass | Pass | `AIMedia.Editor.MediaIO.EncodeDecodeCompletes` passes on both platforms |
| Decode Video | Pass | Pass | `AIMedia.Editor.MediaIO.EncodeDecodeCompletes` passes on both platforms |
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
- Fixed Windows FFmpeg discovery to handle WinGet installs, `where ffmpeg`, and `.bat`/`.cmd` wrappers
- Removed FFmpeg stdout/stderr pipe capture for media encode/decode/snapshot external processes so Windows no longer stalls after output generation
- Verified macOS editor rebuild still succeeds after the Windows-specific compatibility fix
- Verified Windows editor rebuild succeeds on `E:\\UEProject\\AIVideo`
- Verified Windows project open succeeds via `UnrealEditor-Cmd.exe`
- Verified Windows automation tests pass:
  - `AIMedia.Editor.GraphSchema.CommonNodes`
  - `AIMedia.Editor.PreviewResolver.RealtimeChain`
  - `AIMedia.Editor.MediaIO.EncodeDecodeCompletes`
- Verified Windows manual smoke test reported no major issues after the automation pass
- Current shared behavior rules now include:
  - progress bars only show while nodes are executing
  - preview windows must be reopenable and brought back to front from node double-click
  - image generation source pins reject non-image inputs at connection time
  - image generation and snapshot node interaction rules are shared across both platforms
  - normal sequence/video node thumbnails still use hover-play, but expanded preview stays click-to-play only
  - `Snapshot Frame` source preview is frame-selection-only: no hover-play, no click-to-play, slider drives both inline and expanded preview in sync

## Next steps

1. Continue feature work on macOS on the same shared branch.
2. After each Mac-side feature change, re-run targeted Mac validation first.
3. Sync the same branch to Windows only when the next cross-platform feature checkpoint is ready.
