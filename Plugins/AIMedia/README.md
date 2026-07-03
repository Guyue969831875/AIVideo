# AI Media Workflow 插件规划与当前实现

最后更新：2026-07-04

## 目标

这是一个 **UE Editor 插件（Mac / Win 共用同一套代码）**，用于在 UE 内通过无限画布节点图组织媒体生成与处理流程：

- Render 节点直接绑定 `Level / Sequence / Render Preset`
- 使用 **MRQ / Movie Render Pipeline**
- 输出 `Image / FrameSequence`
- 接入 **ComfyUI**
- 提供媒体 IO、预览、对比、缓存、导出、编码等节点
- 所有长任务节点必须提供：
  - 节点级进度
  - Jobs 面板进度
  - 失败/取消/完成状态

---

## 当前框架总览（重要）

这一版插件现在可以分成 **5 个核心层** 来理解：

### 1）资产层：工作流真正存什么

核心资产仍然是：

- `UAIMediaWorkflowAsset`
- `UAIMediaGraphNode`

其中 `WorkflowAsset` 现在主要持有三类持久化数据：

#### A. Graph 本体

- 节点
- 连线
- 节点参数

#### B. `NodeOutputSnapshot`（正式输出快照，只给离线节点）

表示“这个离线节点最后一次真正产出了什么”。

典型字段包括：

- `OutputType`
- `PrimaryPath`
- `ResolvedFiles`
- `PreviewPath`
- `PosterPath`
- `Metadata`
- `UpdatedAt`
- `bOutputReady`

用途：

- 编辑器重开后恢复离线节点结果
- 实时节点向左追溯正式数据源
- 下游离线节点执行时读取稳定输入

#### C. `NodeViewState`（视图状态，只存怎么看）

表示“这个节点当前怎么看这份数据”，而不是“产出了什么”。

当前主要保存：

- `SelectedFrameIndex`
- `CompareSplitRatio`
- 其他后续扩展的局部视图状态

用途：

- `RenderSequence` 节点记住当前停留帧
- `Compare` 记住分割线位置
- 重开工程后恢复节点预览视角

---

### 2）执行层：节点怎么跑

执行入口在 `UAIMediaEditorSubsystem`。

当前执行框架已经固定为两类节点：

#### 离线节点

这类节点：

- 有 `Run` 按钮
- 会真正执行
- 会真正落盘
- 成功后会写 `NodeOutputSnapshot`

当前属于离线节点的典型类型：

- Render
- Encode / Decode
- Import / Export
- Comfy
- Cache Result

#### 实时节点

这类节点：

- 右上角绿色圆点
- 没有 `Run`
- 不负责产出正式媒体结果
- 只负责被动刷新显示

当前属于实时节点的典型类型：

- Preview
- Preview Media
- Compare
- Path / Metadata（只读展示类）

---

### 3）传播层：离线节点完成后怎么往右刷新

当前规则已经明确：

1. 用户手动运行一个离线节点
2. 离线节点成功后，文件先真实落盘
3. 系统写入该节点的 `NodeOutputSnapshot`
4. 然后从该节点向右扫描后继
5. 如果后继是**实时节点**，就触发刷新
6. 如果实时节点右边还是实时节点，就继续向右传播
7. 一旦遇到下一个**离线节点**，自动传播停止

也就是说：

- **自动刷新只负责刷新实时节点**
- **不会自动帮用户继续执行后面的离线节点**

---

### 4）解析层：实时节点显示的数据从哪里来

实时节点现在不再把自己当正式输出源。

它们的显示逻辑统一走：

- `AIMediaPreviewResolver`

解析规则：

1. 先看当前节点是不是有上游连接
2. 如果上游是离线节点，优先读上游 `NodeOutputSnapshot`
3. 如果上游是实时节点，就继续沿引用链往左追
4. 直到命中最近的离线正式快照
5. 再叠加当前节点自己的 `NodeViewState`

因此：

- 两个连续实时节点不会复制媒体数据
- 它们共享同一个离线正式来源
- 但各自仍然可以有不同的视图状态

---

### 5）显示层：节点本体 / Jobs / 预览怎么同步

当前显示层分三块：

#### A. `ProgressInfo`

用于节点本体显示：

- `Status`
- `ProgressPercent`
- `CurrentStage`
- `StatusText`
- `ErrorMessage`
- `StartedAt / UpdatedAt`

以及一部分预览显示缓存字段。

#### B. `Jobs`

用于全局 Jobs 面板：

- 工作流名
- 来源节点
- 状态
- 百分比
- 当前阶段
- 输出路径
- 错误信息

#### C. Preview Resolver + Viewport

用于真正把媒体画出来：

- 节点小预览
- 放大预览
- Compare 缩略图
- Compare 放大视图

---

## 当前预览框架（重要）

预览系统现在已经是独立框架，后续大多数节点都应该复用它，而不是各写各的。

### 组件拆分

#### `SAIMediaPreviewViewport`

单媒体预览组件，负责：

- Image 预览
- FrameSequence 预览
- Video 预览
- 双击放大
- 序列帧滑条
- 视频播放 / 暂停 / 循环

#### `SAIMediaCompareThumbnail`

Compare 节点在画布上的缩略图。

负责：

- A / B 同画布裁剪显示
- 分割线缩略显示

#### `SAIMediaCompareViewport`

Compare 放大预览窗口。

负责：

- 放大后的单画布对比
- A / B 居中对齐
- 分割线拖拽

### 预览数据来源规则

#### Image

- 直接读 `PreviewFilePath`

#### FrameSequence

- 读 `PreviewSequenceFiles`
- 当前显示哪一帧由 `PreviewFrameIndex / NodeViewState.SelectedFrameIndex` 决定

#### Video

- 静态缩略图优先读 `poster_frame_path`
- 真正播放时才打开视频媒体源

这样做的目的：

- 静态状态尽量不占用 mp4
- 缩小重复 Run 时的视频锁文件概率

### 当前预览框架里的几个重要约束

1. **缩略图和放大视图可以共享同一份视频会话**
   - 但关闭放大窗口时必须回收播放状态

2. **Sequence 停止播放时必须恢复到当前帧**
   - 不能误走视频的刷图逻辑

3. **静态纹理必须显式持有**
   - 否则节点小视口里的图可能被回收掉

4. **放大窗口关闭必须统一走关闭回调**
   - 不管是点自定义 Close 还是系统右上角 X

5. **视频 poster 与视频本体要分离**
   - 不能再把 mp4 文件本身当图片 poster 用

6. **放大预览必须能被重新拉回前台**
   - 双击节点预览图时，如果放大窗口已经存在但被隐藏、最小化或被主画布压住，必须恢复并重新拉到前面

7. **所有节点上的执行进度条只在执行中显示**
   - 节点完成、失败或取消后，进度条应消失，不长期占据节点顶部

### 最近已补上的预览稳定性修复

- 放大 Preview 视频关闭后，统一释放播放占用，避免再次 Run 时 mp4 被锁
- EncodeVideo 现在会沿用上游 `poster_frame_path`，静态预览不再把 mp4 当海报图
- Sequence 缩略图纹理已改为显式持有，降低节点小视口预览丢失概率
- 鼠标滑过 `RenderSequence` 缩略图时，停止播放会恢复当前帧，不再错误清空画面
- 所有放大预览窗口已改为编辑器原生子窗口；重复双击节点预览时会优先恢复并拉到前台

---

## 当前交互规范（2026-07-03）

这部分记录当前已经确定下来的节点交互规范，后续继续开发时默认按这里保持一致。

### 1）节点执行与进度

- 离线节点保留 `Run`
- 实时节点保持绿点，无 `Run`
- 节点顶部进度条只在 `Queued / Running` 时显示
- 成功、失败、取消后进度条消失，仅保留结果或错误状态

### 2）预览交互

- 节点小预览支持双击放大
- 放大窗口被隐藏、最小化或压到主界面下方后，再双击节点预览必须能重新拉回前台
- 放大预览里的播放控制以**单击切换播放/暂停**为准
- 鼠标悬停自动播放只允许用于节点内缩略预览，不应该作为放大预览的主交互
- 视频与序列帧暂停后必须停留在当前帧，不能跳回第一帧
- 所有节点预览区横向宽度保持统一，纵向根据媒体比例自适应

### 3）Compare 预览规范

- Compare 节点画布内预览保持单一居中内容区域
- A / B 两侧使用同一套中心对齐基准，不应各自拉伸变形
- 当 A / B 比例不同，应该保持各自原始比例，不能为了填满而拉伸
- 放大 Compare 与节点内 Compare 的分割线位置需要同步

### 4）图片生成节点规范

- `Image Generation` 节点统一承载文生图与图生图
- 节点内可切换 `Text` / `Image`
- 模型、比例都使用下拉框
- 比例显示使用线框圆角矩形图标，不使用纯色块
- 比例与尺寸压缩在同一行，并保持这一行高度固定
- 提示词输入框宽度固定，内容自动换行；文本过长时使用滚动，不允许节点被文本顶宽
- 多张参考图可同时接入，节点内应显示引用序号与图片名
- 提示词内允许用 `@序号` 引用参考图
- 图生图输入只接受图片链路；视频和序列帧在连线阶段就应直接禁止连接

### 5）快照节点规范

- `Snapshot Frame` 节点允许输入视频或序列帧
- 节点内只提供可拖动的帧进度选择能力，不提供播放行为
- 节点小预览、双击放大预览都必须共享同一个当前选中帧
- 拖动时应实时预览对应帧
- 视频输入时，状态文本应显示基于 `frame_rate * duration_seconds` 推导出的 `Frame X / Total`
- 序列帧输入时，状态文本同样显示 `Frame X / Total`
- 输出固定为单张图片

### 6）节点复制规范

- 节点复制出的新节点应默认偏移到原节点右侧，避免完全重叠
- 复制时保留输入连线
- 不保留输出连线，避免复制后与下游发生冲突
- 单输入节点默认只允许一个输入连接；特殊节点除外

---

## 当前核心类关系（交接用）

下面这部分是给后续继续开发的人看的，重点是“改一个功能时应该先去看哪层”。

### 1）资产与运行时数据

- `UAIMediaWorkflowAsset`
  - 工作流资产本体
  - 持有 Graph、`NodeOutputSnapshots`、`NodeViewStates`

- `UAIMediaGraphNode`
  - 所有节点的共同基类
  - 节点参数、节点 Guid、执行显示状态都挂在这里

- `FAIMediaNodeOutputSnapshot`
  - 离线节点正式输出快照
  - 给恢复、下游执行、实时预览解析使用

- `FAIMediaNodeViewState`
  - 节点视图状态
  - 给序列帧选中帧、Compare 分割线、后续更多 UI 状态使用

- `FAIMediaNodeProgressInfo`
  - 节点本体当前状态显示
  - 更偏 UI / 执行态，不等于正式输出

### 2）编辑器执行主控

- `UAIMediaEditorSubsystem`
  - 当前整个执行系统的主入口
  - 负责：
    - 执行节点
    - 创建 Job
    - 驱动 MRQ / FFmpeg / Comfy
    - 写入 `NodeOutputSnapshot`
    - 向右刷新实时节点
    - 广播 Preview release / resume / refresh 通知

- `FAIMediaWorkflowRun`
  - 一次工作流运行时上下文
  - 负责：
    - 本次 Run 包含哪些节点
    - 哪些待执行 / 执行中 / 已完成
    - 离线节点的临时输出缓存

- `FAIMediaJob`
  - Jobs 面板记录
  - 负责显示和历史，不是正式媒体资产来源

### 3）预览解析与显示

- `AIMediaPreviewResolver`
  - 实时节点 / 节点预览的统一解析器
  - 负责沿着引用链向左找到真正的离线正式快照

- `SAIMediaPreviewViewport`
  - 单媒体预览组件
  - 节点小预览和普通放大预览都走它

- `SAIMediaCompareThumbnail`
  - Compare 节点在画布里的缩略图

- `SAIMediaCompareViewport`
  - Compare 放大预览窗口

### 4）编辑器恢复层

- `FAIMediaWorkflowEditorToolkit`
  - 工作流编辑器 UI 主体
  - 负责：
    - 打开资产时恢复节点显示状态
    - 应用 snapshot / job / view state 到节点显示
    - 恢复当前选中帧、Compare 分割线等可视状态

---

## 当前执行时序（重要）

### A. 离线节点执行时序

以 `RenderSequence / EncodeVideo / Comfy` 这类离线节点为例：

1. 用户点击节点 `Run`
2. `UAIMediaEditorSubsystem::ExecuteNode()` 建立一次 `WorkflowRun`
3. 收集该节点执行所需输入
4. 校验参数是否合法
5. 节点进入 `Queued -> Running`
6. 真正执行：
   - Render 走 MRQ
   - Encode/Decode 走 FFmpeg
   - Comfy 走 HTTP
7. 执行完成后，结果文件先真实落盘
8. 写入 `FAIMediaNodeOutputSnapshot`
9. 更新 `FAIMediaJob`
10. 更新节点 `ProgressInfo`
11. 向右扫描并刷新所有连续实时节点
12. 遇到下一个离线节点停止传播

### B. 实时节点刷新时序

以 `Preview / Compare / PreviewMedia` 为例：

1. 上游离线节点完成
2. `Subsystem` 找到右侧实时节点
3. 下发目标节点刷新通知
4. 实时节点不做正式执行产出
5. 实时节点通过 `AIMediaPreviewResolver` 向左追溯数据源
6. 命中最近离线节点的正式快照
7. 再叠加自己的 `NodeViewState`
8. 更新自己的 `ProgressInfo` 与本地预览显示

### C. 编辑器重开恢复时序

1. 打开 `WorkflowAsset`
2. `FAIMediaWorkflowEditorToolkit` 恢复节点显示状态
3. 对离线节点：
   - 优先恢复 `NodeOutputSnapshot`
4. 对实时节点：
   - 优先重新走 resolver 从上游快照重建显示
5. 再应用 `NodeViewState`
   - 例如序列帧停留帧
   - Compare 分割线
6. 老版本遗留数据仅作为兼容迁移回退

---

## 新增一个节点时应该接哪几层（开发规范）

后续新增节点时，不要只改一个类就结束，通常至少要过下面这张表。

### 1）先判断：它是离线节点还是实时节点

#### 如果是离线节点

必须具备：

- 手动 `Run`
- 执行状态更新
- 成功后正式输出落盘
- 写 `NodeOutputSnapshot`
- 能给下游实时节点提供稳定输入

典型例子：

- Render
- Encode / Decode
- Import / Export
- Comfy

#### 如果是实时节点

必须具备：

- 绿点标识
- 无 `Run`
- 不保存正式输出快照
- 仅依赖 resolver 显示上游结果
- 如有局部 UI 状态，写到 `NodeViewState`

典型例子：

- Preview
- Compare
- PreviewMedia

### 2）新增节点时的最少接入点

#### A. Runtime 节点类

通常要新增或扩展：

- `UAIMediaGraphNode` 子类
- 默认参数
- Pin 定义

#### B. Graph 右键创建入口

通常要改：

- `AIMediaGraphSchema.cpp`

确保：

- 右键能创建
- Pin 类型正确
- 默认节点标题正确

#### C. 执行层

通常要改：

- `UAIMediaEditorSubsystem`

如果是离线节点，要补：

- 参数校验
- 输入收集
- 执行逻辑
- 进度更新
- 输出快照持久化

如果是实时节点，要补：

- `IsRealtimeNode()` 判定
- 必要的被动刷新逻辑

#### D. 预览解析层

如果这个节点要显示媒体预览，通常要看：

- `AIMediaPreviewResolver.cpp`

明确：

- 它显示的是自己的正式输出
- 还是显示上游引用结果
- 是否需要读 `NodeViewState`

#### E. 节点 UI

通常要看：

- `SAIMediaGraphNode.cpp`

确认：

- 标题区按钮对不对
- 是否显示绿点 / Run
- 是否接入预览视口
- 是否要暴露帧滑条、分割线等交互

#### F. 恢复层

如果这个节点有视图状态或特殊恢复逻辑，要看：

- `AIMediaWorkflowEditorToolkit.cpp`

确认：

- 工程重开后能不能恢复
- 是否需要把视图状态重新应用回节点显示

### 3）新增节点后的最少验证项

至少要验证：

#### 离线节点

1. 手动 Run 能成功
2. 进度能正常显示
3. 输出文件真实存在
4. `NodeOutputSnapshot` 被写入
5. 重开工程能恢复
6. 右侧实时节点能自动刷新

#### 实时节点

1. 右上角是绿点，不显示 Run
2. 连接上游后能自动显示
3. 断开输入后能清理状态
4. 重开工程后能重新从上游快照恢复
5. 不会错误写自己的正式输出快照

---

## 当前最容易踩的坑（重要）

### 1）不要把 `ProgressInfo` 当正式输出源

`ProgressInfo` 主要是显示层状态，不应该再被当成最终稳定数据源使用。

真正稳定来源应优先是：

1. `NodeOutputSnapshot`
2. `NodeViewState`
3. resolver 现算结果

### 2）不要让实时节点生成自己的正式媒体副本

否则会出现：

- 数据越来越多
- 重开工程状态混乱
- 下游不知道该信谁

### 3）不要让视频静态缩略图默认长期打开 mp4

否则最容易出现：

- EncodeVideo 重复 Run 报锁文件
- Preview 放大后关闭仍占用文件

### 4）不要把“视图状态”写进“正式输出”

例如：

- 当前选中第几帧
- Compare 分割线位置

这些应该写 `NodeViewState`，不应该污染正式输出快照。

### 5）不要在鼠标 hover 交互里误清空最终缩略图

FrameSequence 的 hover 播放只是临时播放体验：

- 鼠标移开后应恢复当前帧
- 不能把预览刷成空

### 6）不要让旧 Job 覆盖新节点状态

编辑器恢复或刷新时，要注意：

- 新的节点显示状态
- 不能再被较旧的 JobHistory 反向覆盖

---

## 当前 v1 已完成

### Graph / Editor

- 自定义 Workflow Asset
- 自定义 Graph Schema
- 右键创建常用节点
- 节点级 Run 按钮
- Jobs 面板
- 节点与 Jobs 面板联动
- 节点删除恢复正常
- 节点执行结果、预览路径、完成状态已持久化到 Workflow Asset
- 工程重开后，已完成节点可直接恢复预览与状态，不需要重新点击渲染
- 节点执行架构已区分：
  - **离线节点**：保留 `Run`
  - **实时节点**：右上角绿点、无 `Run`
- 离线节点完成后，会继续向右传播到后继**实时节点**
- 实时节点刷新通知已改为按**目标节点 NodeId**精确下发，避免串节点与误刷新

### Render

- `Render Still`
- `Render Sequence`
- 节点中直接绑定：
  - `TargetLevel`
  - `TargetSequence`
  - `RenderPreset`
  - 输出模式 / 输出格式 / 局部覆写
- 后台调用 **MRQ**
- 渲染进度同步到节点和 Jobs

### Preview

- 普通节点通用预览视口
- 双击画面放大
- 图片 / 序列帧 / 视频播放按钮
- 可复用预览组件
- `Render Sequence` 预览已支持可拖动时间/帧进度条
- 可停留在任意帧作为当前预览帧
- 当前预览帧会持久化保存到 Workflow Asset
- 工程重开后仍能恢复到上次停留的那一帧
- 拖动序列帧时已改为：
  - 拖动过程中只更新预览
  - 松手后再持久化保存
  - 避免拖动过程中频繁刷新/重建节点导致卡顿或崩溃
- `RenderSequence` / 序列帧节点的小预览现在遵循：
  - 鼠标进入时可临时播放
  - 鼠标移开后恢复到当前选中的那一帧
  - 当前帧不应因为 hover 播放结束而被清空
- `Snapshot Frame` 节点的源预览属于例外：
  - 不响应 hover 播放
  - 不响应单击播放 / 暂停
  - 只允许通过进度条拖动选帧
  - 放大预览也保持同样规则
- 预览体系按“普通预览 / Compare 预览”拆分：
  - `SAIMediaPreviewViewport`：单媒体预览
  - `SAIMediaCompareThumbnail`：节点内 Compare 缩略图
  - `SAIMediaCompareViewport`：Compare 放大预览
- Preview 已接入“目标节点刷新通知”：
  - 上游离线节点完成后，若右侧是 Preview 这类实时节点，会自动刷新
  - 刷新会清掉本地预览缓存并重新读取最新输出
- 后续其他节点需要自定义预览时，优先复用这套预览架构扩展

### Compare

- `Compare Media` 节点
- 双输入 `A / B`
- 单 Compare 预览框
- 放大预览窗口
- 节点内 Compare 缩略图已改为纯画面预览，不再叠加灰色按钮层
- 放大 Compare 已改为单一居中内容矩形：
  - A / B 两侧画面共用同一个居中画布区域
  - 分割线与左右裁剪共用同一套几何基准
  - 分割线居中时，A / B 画面也保持居中对齐
- Compare 读取上游序列节点时，会优先使用上游当前停留的预览帧
- 上游 `Render Sequence` 改变当前预览帧后，Compare 会跟随该选中帧显示
- Compare 拖拽分割线已支持节点缩略图与放大窗口同步
- Compare 放大窗口可用于后续继续扩展播放、标注、参考线与更多对比模式
- 节点 Run 只运行当前 Compare 节点，不重置上游节点状态
- Compare 缩略图 / 放大视图已接入“目标节点刷新通知”
- 上游离线节点完成后，若右侧是 Compare 这类实时节点，会自动刷新并重新读取 A / B 最新输入

### Media IO

- Import Image
- Import Sequence
- Import Video
- Export Image
- Export Sequence
- Encode Video（已支持基于 FFmpeg 的 MP4 / M4V / MOV 序列帧合成）
- Decode Video
- Preview Media
- FFmpeg 编解码执行链路已做第一轮编辑器性能优化：
  - 外部进程进度刷新做节流
  - FFmpeg 进度文件读取改为低频轮询
  - Jobs 面板高频广播的 UI 开销已降低
- EncodeVideo 当前关键约束：
  - 正式输出文件名保持稳定，不靠自动改名规避问题
  - 重新 Run 前会先请求相关预览释放占用
  - 静态视频缩略图优先显示 poster，不主动长期占用 mp4

### Utility

- Cache Result
- Path / Metadata
- Preview
- Compare Media

---

## ComfyUI 当前实现状态

目前已经有基础节点与基础 HTTP 链路：

### 节点

- `Load Comfy Workflow`
- `Override Workflow Parameters`
- `Submit Comfy Job`
- `Fetch Comfy Result`

### 已有能力

- 读取 workflow JSON
- 基于路径覆写 JSON 参数
- POST 到 ComfyUI `/prompt`
- 轮询 `/history/{prompt_id}`
- 从本地 Comfy 输出目录收集结果
- 将结果继续传给下游节点

### 本次开始接入的增强

为了让 ComfyUI 真正可用于 UE 输出结果，需要把“输入文件注入到 workflow”补齐。

本次实现目标：

1. **Comfy 输入目录配置**
   - 新增 `ComfyInputDirectory`

2. **Submit 节点支持输入媒体注入**
   - 可把上游输入文件复制到 Comfy 输入目录
   - 可把复制后的文件名或路径写入 workflow JSON 的指定字段

3. **Fetch 节点支持结果子目录过滤**
   - 用 `ResultSubfolder` 限制只收指定子目录的输出

4. **Comfy 节点进度文案更明确**
   - 输入准备
   - 提交
   - 轮询
   - 下载结果 / 完成 / 失败

---

## ComfyUI v1 推荐使用方式

### 推荐工作流

`Render Sequence / Render Still`
-> `Load Comfy Workflow`
-> `Override Workflow Parameters`
-> `Submit Comfy Job`
-> `Fetch Comfy Result`
-> `Preview / Export / Encode`

### 推荐约定

- Comfy workflow 内使用一个明确的图片输入字段
- 在 `Submit Comfy Job` 节点里配置：
  - `InputMediaOverridePath`
  - 是否复制输入到 `ComfyInputDirectory`
- 若 workflow 输出落到特定子目录，配置：
  - `ResultSubfolder`

---

## 下一步计划

### 视频合成 / 视频输入前置能力

- 完善 `Encode Video` 节点，优先稳定支持 MP4 工作流
- 统一 FrameSequence -> MP4 作为 Render / Comfy 之间的视频边界能力
- 为后续“视频输入 ComfyUI”准备标准化视频导入/解码/再编码链路
- 后续补充：
  - 音频合流
  - 可变帧率处理
  - 更多编码器 / 容器格式
  - 继续优化 Encode/Decode 运行时主线程开销
  - 必要时将 FFmpeg 进度解析完全下放到后台异步

### ComfyUI

- 工作流 JSON 中可覆写参数自动扫描
- 工作流参数面板化
- 支持多输入映射
- 支持序列帧逐帧提交 / 批量处理
- 更细粒度 Comfy 执行进度
- WebSocket 实时状态替代纯 history 轮询

### Compare

- 拖拽手柄增强
- A / B 标签
- 支持更多对比模式：
  - 左右擦除
  - 上下擦除
  - 差异图 / 混合模式
- Compare 放大视口工具条继续细化（按钮、状态、播放控制布局）

### Persistence / Reliability

- 编辑器重开后进行中的任务恢复策略
- 历史结果缓存管理
- 更完整的错误恢复与重试
- 继续加强序列帧预览/Compare/Jobs 三者之间的状态一致性

---

## 节点执行框架（当前主架构）

### 总目标

把节点拆成两类：

- **离线节点**：真正执行、真正产出、保存正式输出快照
- **实时节点**：不再保存大快照，只保留上游引用 + 自己的局部视图状态

这部分已经不是“概念设计”，而是当前正在使用的主框架。

### 状态职责边界

#### `NodeOutputSnapshot`

- 只属于**离线节点**
- 代表“这个节点已经正式产出了什么”
- 会跟着 Workflow Asset 一起持久化
- 是后续所有实时节点往左追溯时最终要命中的正式数据源

#### `NodeViewState`

- 只保存“怎么看”，不保存“产出了什么”
- 当前主要承载：
  - `SelectedFrameIndex`
  - `CompareSplitRatio`
  - 其他后续会扩的局部视图状态

#### `ProgressInfo`

- 主要职责收敛为：**执行状态 + 节点本体显示**
- 运行中继续承载：
  - `Status`
  - `ProgressPercent`
  - `CurrentStage`
  - `StatusText`
  - `ErrorMessage`
  - `StartedAt / UpdatedAt`
- 其中预览相关字段现在更偏**显示层缓存 / 兼容层**
- 对实时节点来说，成功后的预览内容应优先由 resolver 重新从引用链解析，而不是把自己当作新的正式输出源

### 新数据规则

#### 离线节点保存

- `OutputType`
- `PrimaryPath`
- `ResolvedFiles`
- `PreviewPath`
- `PosterPath`
- `Metadata`
- `UpdatedAt`
- `Revision`

离线节点完成后的闭环：

1. 节点执行成功
2. 结果文件真实落盘
3. 写入 `NodeOutputSnapshot`
4. 再向右触发后继实时节点刷新

#### 实时节点保存

- 上游引用
- `SelectedFrameIndex`
- `SplitRatio`
- 其他局部视图状态
- 实时节点执行成功后，只更新自己的显示状态与引用结果，不生成新的 `NodeOutputSnapshot`
- 如果上一个节点也是实时节点，则继续沿引用链向左解析，直到命中最近的离线正式快照，不额外复制一份媒体数据
- 如果实时节点右边还是实时节点，第二个实时节点拿到的仍然是“更左边的离线快照 + 前面实时节点的视图状态解析结果”，不是再落一份自己的媒体副本
- 运行时临时 `Run.Outputs` 只缓存离线节点结果；实时节点不再把自己的输出再塞进一份执行缓存给下游复用
- 持久化到 `JobHistory` 时，实时节点也只保留执行历史，不再把预览媒体字段当成正式持久化结果写进去
- 节点上拖动预览帧时，正式持久化只写 `NodeViewState.SelectedFrameIndex`，不再回写一份 `JobHistory` 预览结果
- 节点上切换预览帧后，会立刻重新应用当前工作流的可视状态，让右侧实时节点直接基于新的视图状态重新解析上游结果
- 实时节点“是否已经能显示”的判断，也优先按 resolver 现算，而不是只相信节点上残留的一份旧 `ProgressInfo`
- Compare 的分割线位置也归到 `NodeViewState`，优先读视图状态，旧节点属性只作为兼容回退
- `AIMediaPreviewResolver` 现在只把旧 `ProgressInfo` 当作兼容层：仅当节点还没有正式快照、工作流里也还没有这个节点的持久化 `JobHistory` 记录、且旧预览文件仍真实存在时才回退使用
- 编辑器重开恢复时，`JobHistory` 里的成功记录若已经找不到真实输出文件，也不会再把节点恢复成假成功
- 对老资产里只有 `JobHistory`、但还没有 `NodeOutputSnapshots` 的成功节点，编辑器恢复时会做一次轻量迁移，把可用结果补进正式快照；如果是序列帧成功记录，也会把当时选中的帧同步迁到 `NodeViewState`
- 编辑器恢复时，离线节点的 `JobHistory` 现在更偏“执行状态来源 / 兼容迁移来源”；真正的预览恢复优先级仍是 `snapshot > realtime resolver > legacy migration`

### 新刷新规则

1. 离线节点完成并落盘
2. 系统向右扫描后继
3. 连续刷新实时节点
4. 如果右侧还是实时节点，就继续沿引用链往左找正式快照
5. 遇到下一个离线节点或链路结束则停止

### 一个典型闭环

`RenderSequence(离线) -> Preview(实时) -> PreviewMedia(实时) -> EncodeVideo(离线)`

执行规则是：

1. `RenderSequence` 渲染成功，写正式 snapshot
2. `Preview` 被动刷新，只解析并显示上游 snapshot
3. `PreviewMedia` 再往左追，命中的仍然是 `RenderSequence` 的正式 snapshot
4. 到 `EncodeVideo` 为止停止自动传播，等用户手动 Run

这样做的结果是：

- 中间两个实时节点都不会额外复制媒体数据
- 只会共享同一个正式来源
- 但各自仍可保留自己的帧选择、分割线、显示方式等视图状态

### 设计目的

- 避免实时节点复制整份结果
- 避免重开工程后状态散掉
- 避免 Preview / Compare / 后续实时节点靠 JobHistory 猜测数据
- 让渲染输出、预览、对比、视频编码之间的数据链路更稳定
- 重开工程时，实时节点优先重新解析上游快照；离线节点若上次停在 `Queued/Running`，会恢复为 `Needs Retry`，避免假 Running

### 当前落地情况

已经完成：

1. 离线节点正式输出已落到 `NodeOutputSnapshot`
2. 实时节点已改成引用链解析，不再复制媒体数据
3. Preview / Compare / PreviewMedia 已统一走 resolver 主链
4. 实时节点持久化到 `JobHistory` 时，已不再保存预览媒体字段
5. 编辑器恢复时，序列帧 legacy success 迁移也会带上选中的帧状态

当前还在继续收口的地方：

1. 继续缩减 `ProgressInfo` 对旧预览字段的兼容职责
2. 继续缩减 `JobHistory` 在离线节点恢复里的媒体参与面
3. 只在真正的 legacy migration 窗口里保留旧 `ProgressInfo` / `JobHistory` 预览回退

---

## 当前限制

- 当前以 `UE 5.8` 的 `macOS Editor + Windows Editor` 共用同一套插件代码为准
- ComfyUI 首版仅支持本机直连
- Comfy 输入映射当前为“单字段注入”的第一版
- 序列帧直接喂给 Comfy 的完整批处理流程尚未完成
- Compare 当前以左右擦除模式为主，A / B 标签、拖拽手柄视觉强化、更多对比模式仍在后续计划中
- 进行中的任务在重开后当前仍不会自动续跑，只会恢复到最近一次已落盘状态

---

## 本机完整编译流程（UE 5.8）

以下流程已按本机路径整理：

- UE 安装目录：`D:\Program Files\UE\UE_5.8`
- 项目目录：`E:\UEProject\AIVideo`
- 项目文件：`E:\UEProject\AIVideo\AIVideo.uproject`

### 1）编译器 / 构建入口位置

本项目当前直接使用 UE 自带构建脚本编译，不依赖先打开编辑器手点编译。

关键入口：

- 项目文件生成脚本：`D:\Program Files\UE\UE_5.8\Engine\Build\BatchFiles\GenerateProjectFiles.bat`
- 编辑器目标编译脚本：`D:\Program Files\UE\UE_5.8\Engine\Build\BatchFiles\Build.bat`
- 命令行编辑器：`D:\Program Files\UE\UE_5.8\Engine\Binaries\Win64\UnrealEditor-Cmd.exe`
- 图形界面编辑器：`D:\Program Files\UE\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe`

> 说明：当前工程目录下没有强依赖现成 `.sln` 才能编译；如果需要 VS 工程，可先重新生成 Project Files。

### 2）推荐编译前准备

- 确认已安装 UE 5.8
- 确认 `AIVideo.uproject` 路径无误
- 若需要 VS 工程，先执行一次 Project Files 生成
- 若此前开着编辑器，建议先关闭，避免 DLL 占用和 HotReload 干扰

### 3）生成项目文件（可选，但推荐）

当你需要重新生成 `.sln` / VS 工程时，执行：

```powershell
& 'D:\Program Files\UE\UE_5.8\Engine\Build\BatchFiles\GenerateProjectFiles.bat' -project='E:\UEProject\AIVideo\AIVideo.uproject' -game -engine
```

适用场景：

- 新拉代码后第一次配置工程
- 模块 / 插件结构有调整
- VS 工程丢失或需要刷新

### 4）正式编译 Editor Target

本项目当前主编译命令：

```powershell
& 'D:\Program Files\UE\UE_5.8\Engine\Build\BatchFiles\Build.bat' AIVideoEditor Win64 Development -Project='E:\UEProject\AIVideo\AIVideo.uproject' -WaitMutex -NoHotReload
```

参数说明：

- `AIVideoEditor`：编译当前项目的 Editor 目标
- `Win64 Development`：Windows 64 位开发配置
- `-Project=...`：明确指定 `.uproject`
- `-WaitMutex`：避免并发构建冲突
- `-NoHotReload`：减少编辑器占用下的热重载问题

### 5）编译成功后的打开方式

编译完成后，可直接打开：

```powershell
& 'D:\Program Files\UE\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe' 'E:\UEProject\AIVideo\AIVideo.uproject'
```

如果只想做命令行验证或自动化测试，使用：

```powershell
& 'D:\Program Files\UE\UE_5.8\Engine\Binaries\Win64\UnrealEditor-Cmd.exe' 'E:\UEProject\AIVideo\AIVideo.uproject'
```

### 6）本机已验证结果

- 已在本机成功编译 `AIVideoEditor`
- 当前主编译入口确认就是：
  - `D:\Program Files\UE\UE_5.8\Engine\Build\BatchFiles\Build.bat`
- 当前图形编辑器入口确认就是：
  - `D:\Program Files\UE\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe`
- 当前命令行测试入口确认就是：
  - `D:\Program Files\UE\UE_5.8\Engine\Binaries\Win64\UnrealEditor-Cmd.exe`
- 当前编译仅有少量弃用警告，不影响构建成功

### 7）常用排查点

- 如果编译时报模块占用：
  - 先关掉 `UnrealEditor.exe`
- 如果 VS 工程不对：
  - 重新执行一次 `GenerateProjectFiles.bat`
- 如果命令行测试启动时报平台 / SDK 问题：
  - 参考下面“本机自动化测试流程（UE 5.8）”中的 `-NoAutoSDK` 与 `UE_SDKS_ROOT` 处理

---

## 本机自动化测试流程（UE 5.8）

由于本机环境里：

- `UE_SDKS_ROOT` 可能触发 AutoSDK 平台校验
- 本机 `DerivedDataCache` 当前没有可写节点

所以命令行测试建议固定加上以下处理：

- 清掉当前进程里的 `UE_SDKS_ROOT`
- 加 `-NoAutoSDK`
- 加 `-DDC-ForceMemoryCache`

### 节点执行与右向实时刷新验证

已验证可用命令：

```powershell
$env:UE_SDKS_ROOT=''; Remove-Item Env:UE_SDKS_ROOT -ErrorAction SilentlyContinue; & 'D:\Program Files\UE\UE_5.8\Engine\Binaries\Win64\UnrealEditor-Cmd.exe' 'E:\UEProject\AIVideo\AIVideo.uproject' -Unattended -NullRHI -NoSound -nop4 -Multiprocess -NoAutoSDK -DDC-ForceMemoryCache -TestExit='Automation Test Queue Empty' -ExecCmds='Automation RunTests AIMedia.Editor.Subsystem.NodeExecutionAndCompare; Quit'
```

### 当前已验证结果

- `AIMedia.Editor.Subsystem.NodeExecutionAndCompare`：**Success**

该测试当前已覆盖：

- 节点执行基础链路
- Render Sequence 右键创建兜底验证
- Compare / Preview / PathMetadata 实时节点判定
- 离线节点完成后的右向实时节点刷新通知
- 已连接的 `Preview / Compare` 会被自动刷新
- 未连接的实时节点不会被误刷新
- `Preview` 收到目标通知后会清缓存并重读预览
- `Compare` 收到目标通知后会清缓存并重读输入画面

### 本轮排查确认的关键问题

这次“渲染后向右更新没效果”的核心问题，已确认主要来自两层：

1. **Subsystem 刷新通知目标不对**
   - 之前更多是按“源节点 Job”发通知
   - `Preview / Compare` 本身又按自己的 `NodeId` 做过滤
   - 结果就是右侧实时节点经常收不到真正属于自己的刷新通知

2. **编辑器工具层可能把实时节点的新状态又覆盖回旧 Job**
   - `FAIMediaWorkflowEditorToolkit::RestoreLatestNodeVisualState()`
   - 之前会无条件用最新 Job 回填节点状态
   - 现在已加保护：
     - 若节点当前 `ProgressInfo.UpdatedAt` 比 Job 新
     - 则不再用旧 Job 覆盖实时节点的新状态

3. **这条右向刷新链路不依赖节点类别特判**
   - `Render / Import / Encode / Comfy` 等离线节点
   - 最终都会落到 `UAIMediaEditorSubsystem::CompleteNodeExecution()`
   - 右向实时节点刷新就是在这里统一触发的
   - 所以本轮自动化验证覆盖到的离线完成链路，同样适用于 `Render Still / Render Sequence`
