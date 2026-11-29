# 图形 API 与渲染后端架构设计文档

版本：v1.4（基于 `RHI v1.2`、高阶多通道 `SceneRenderer`（Bindless PBR / 动态 TLAS `RayQuery` / `R-03` Meshlet）与 Vulkan 全量对齐）
状态：架构基线冻结，RHI 核心层、Null 后端、真实 Vulkan 后端 M1～M9 与高层 `RenderGraph` / `SceneRenderer` 高阶渲染特性均已端到端验证
适用范围：上层渲染器（Renderer）、Render Graph、图形命令调度与底层 RHI/图形后端（Vulkan / D3D12 / Metal / Null）之间的架构与工程边界
核心约束：上层渲染器仅依赖 RHI 契约；RHI 保持“薄”封装；并行录制隔离线程状态；同步与资源生命周期显式化，禁止原生 API 类型向上渗透。

> 版本说明：本文档基于 [图形API.md](file:///home/antigravity/upload/%E5%9B%BE%E5%BD%A2API.md) 的核心架构思想，结合 [Rhi 设计文档.md](file:///home/antigravity/upload/Rhi%20%E8%AE%BE%E8%AE%A1%E6%96%87%E6%A1%A3.md)（v1.1）与当前 `rhi_v1` 代码基线完成系统化整理，明确“上层渲染逻辑（Render Graph / GPU-Driven / 材质光照）— RHI 抽象层 — 原生图形 API 后端”的完整职责边界、命令缓冲多线程模型、资源/描述符管理策略与跨平台映射规则。
> 阅读方式：第 1～3 章定义系统边界、分层原则与核心概念；第 4 章为面向渲染后端与 Render Graph 的接口草案；第 5 章阐述多线程录制、两阶段屏障、描述符缓存与 GPU 驱动渲染等关键机制；第 6～9 章为契约、验收、里程碑与风险控制；第 10 章与附录记录关键决策、后端映射及错误处理约定。

## 目录

1. 概述
2. 架构分层
3. 核心抽象
4. 接口设计草案（C++ 风格伪代码）
5. 关键机制设计
6. 接口契约矩阵
7. 验收标准
8. 里程碑
9. 风险与对策
10. 决策记录与遗留问题
附录 A 后端差异与映射要点
附录 B 错误码与处理建议
附录 C 版本变更记录
附：文档维护约定

---

## 1. 概述

现代图形 API（DirectX 12、Vulkan、Metal）在命令提交、显存管理、描述符组织和资源同步上的底层范式存在本质差异。设计渲染后端的核心目标，不是用强行抹平差异的“大一统假象”掩盖硬件特性，而是在**上层渲染逻辑**与**底层图形 API**之间建立一套以 **RHI（Render Hardware Interface，渲染硬件接口）** 为核心屏障的统一数据模型与状态机约束，使材质、光照、后处理与 Render Graph 等高层模块彻底脱离平台依赖。

### 1.1 设计目标

- **职责清晰的分层隔离**：上层渲染器仅面向 RHI 抽象编程；新增或切换图形后端（DX12 / Vulkan / Metal）时，上层渲染逻辑零修改。
- **薄封装（Thin Abstraction）原则**：RHI 直接映射现代 GPU 硬件概念（设备、队列、命令缓冲、资源、管线、同步），不向 RHI 下沉场景图、材质、可见性剔除或帧图调度逻辑。
- **多线程并行命令录制**：支持为每个工作上下文/线程分配独立的命令缓冲管理器与持久化命令缓冲池，通过主/次级命令缓冲（Primary / Secondary Command Buffer）榨干多核 CPU 录制吞吐。
- **显式状态追踪与同步抽象**：统一表达资源状态转换与屏障语义，在自动（Render Graph / 两阶段提交）与手动（专家路径）模式下都能无歧义地翻译为 DX12 `ResourceBarrier`、Vulkan `vkCmdPipelineBarrier2` 或 Metal Hazard Tracking。
- **池化回收与描述符缓存**：对缓冲、纹理、栅栏及命令缓冲执行帧内生命周期跟踪与池化复用；通过描述符缓存与按着色器阶段拆分（如 Vertex/Pixel 分离）消除逐帧重建描述符集的 CPU 瓶颈。
- **高层帧图与 GPU 驱动演进**：在 RHI 之上构建声明式 Render Graph（帧图）以自动推导 Pass 依赖与屏障，并支持通过 Indirect Draw 与 Compute Culling 向 GPU-Driven Rendering 演进。

### 1.2 非目标

- **不强求零差异“真空抽象”**：不隐藏各后端的真实硬件上限或特性差异（统一通过 `Caps` 显式暴露并由上层选择回退路径）。
- **不在 RHI 内置高层渲染语义**：RHI 不负责场景剔除、材质系统、着色器源码跨语言编译（GLSL/HLSL → SPIR-V/DXIL/MSL 由离线或上层编译器负责）。
- **不把 Render Graph 强绑定到 RHI 核心**：Render Graph 属于 `renderer/` 高层调度组件，仅消费 RHI 的 `CommandList`、`TransientResourcePool`、`Queue` 与屏障原语，RHI 本身不感知渲染通道拓扑。
- **不承担窗口系统与输入管理**：窗口句柄创建、输入事件与显示模式由平台窗口层负责，渲染后端仅接收原生表面与交换链抽象。

### 1.3 术语与约定

| 术语 | 含义 |
| --- | --- |
| RHI（渲染硬件接口） | 隔离上层渲染器与原生图形 API 的唯一抽象边界 |
| 上层渲染器（Renderer） | 负责场景图、材质、光照、后处理与 Render Graph 调度的后端无关层 |
| 上下文命令管理器（Command Context / Manager） | 绑定到工作线程或 RHI 上下文的管理器，维护持久化命令缓冲池与状态追踪 |
| 主/次级命令缓冲（Primary / Secondary CL） | 主命令缓冲负责队列提交与通道统筹；次级命令缓冲用于多线程并行录制同一通道或独立任务，最终在主线程按序提交 |
| 命令缓冲状态（CommandList State） | 标识命令缓冲生命周期的显式状态（如 `Initial/ReadyForBegin`、`Recording`、`InsideRenderPass`、`Executable`、`Submitted`） |
| 资源状态与屏障（Resource State & Barrier） | 描述资源在特定阶段的可访问语义及跨阶段内存可见性/布局转换指令 |
| 描述符缓存（Descriptor Cache） | 按管线布局、着色器阶段与资源绑定摘要缓存已分配描述符集/表的机制 |
| Render Graph（帧图） | 基于有向无环图（DAG）声明 Pass 资源读写依赖，自动推导执行顺序、别名生命周期与屏障的高层调度器 |
| GPU 驱动渲染（GPU-Driven Rendering） | 由 Compute 着色器完成剔除与参数生成，通过 `Indirect Draw / Dispatch` 驱动 GPU 自主绘制，最小化 CPU 逐对象干预 |

统一约定：

1. **依赖方向单向化**：严格遵守 `Renderer (Render Graph) → RHI API → Platform Backend`，禁止任何反向回调或跨层穿透。
2. **数据模型与对齐显式化**：资源视图、描述符布局、Push Constant 与间接绘制参数缓冲区布局均按硬件对齐契约显式声明。
3. **帧内零全局同步阻塞**：主渲染循环禁止使用 `WaitIdle` 同步帧边界，全部依赖时间线信号量/Fence（`SubmissionToken`）与多帧槽位（`framesInFlight`）推进。
4. **状态确定性**：命令缓冲在 `Begin` / `BeginRenderPass` / `EndRenderPass` / `End` / `Reset` 之间严格受状态机约束；非法转换必须返回确定错误码而非静默忽略。
5. **与 `RHI v1.1` 契约对齐**：本文档涉及的句柄代际、两阶段录制/提交 IR 边界、自动/手动屏障及逐队列延迟回收，均直接继承 [Rhi 设计文档.md](file:///home/antigravity/upload/Rhi%20%E8%AE%BE%E8%AE%A1%E6%96%87%E6%A1%A3.md) 的 `C-01`～`C-55` 规范。

### 1.4 设计原则与权衡

| 原则 | 具体做法 | 代价 / 权衡 |
| --- | --- | --- |
| “薄”封装而非厚抽象 | RHI 直接对应 GPU 概念，场景与材质留在上层 | 上层渲染器需承担更多调度工作，但换来跨后端可预测性与低维护成本 |
| 显式命令录制与状态追踪 | 每线程独立命令管理器 + 严格状态机校验 | 调用方需按帧槽管理命令缓冲归属，但彻底消除锁竞争 |
| 并行录制 + 串行提交 | 次级/多线程 CommandList 并行录制，主线程按确定顺序 `Submit` | 需要预先划分渲染任务与汇总命令队列，确保提交顺序确定性 |
| 缓存与池化优先 | 持久化命令池、帧内暂存池、DescriptorSet 按阶段缓存复用 | 增加缓存失效与水位回收逻辑复杂度，但显著降低 CPU 驱动开销 |
| 帧图（Render Graph）声明式调度 | Pass 声明读写依赖，由帧图编译期推导屏障与瞬态别名 | 引入帧图编译开销（微秒级），但消除了手写复杂管线屏障的出错风险 |
| GPU 驱动裁剪与间接绘制 | 剔除逻辑下沉至 Compute + Indirect Buffer | 调试难度高于 CPU 逐 Draw 提交，需配套 GPU 查询与统计工具观测 |

---

## 2. 架构分层

```
+-------------------------------------------------------------------+
|                        Renderer (上层渲染器)                        |
|   场景图 / 材质系统 / 光照与后处理 / Render Graph (帧图) / GPU剔除   |
+---------------------------------+---------------------------------+
                                  | 仅依赖 RHI 契约（零原生类型）
+---------------------------------v---------------------------------+
|                      RHI 抽象层 (Thin Wrapper)                     |
|   Device / CommandContext / CommandList(Primary & Secondary) /     |
|   Queue / ResourcePool / DescriptorCache / Barrier / Caps / Stats |
+---------------------------------+---------------------------------+
                                  | 平台后端翻译
+---------------------------------v---------------------------------+
|         Dx12RHI       |      VulkanRHI     |  MetalRHI  | NullRHI  |
| (DescriptorHeap /     | (DescriptorSet /   | (Argument- | (契约验证 |
|  ResourceBarrier)     |  ImageMemoryBarrier|  Buffer /  |  与IR快照 |
|                       |  / Sync2)          |  Hazard)   |  重放)   |
+-------------------------------------------------------------------+
```

### 2.1 模块划分

| 模块 | 内容 | 允许依赖 |
| --- | --- | --- |
| `rhi/core` | 基础类型、句柄、`Result`、描述结构、状态枚举、契约校验及设备/命令/资源抽象接口 | 标准库 |
| `rhi/backends/vulkan` | Vulkan 1.2/1.3/1.4 实现（Sync2、Dynamic Rendering、Descriptor Pool） | `rhi/core`、Vulkan ABI/SDK |
| `rhi/backends/d3d12` | DirectX 12 实现（Descriptor Heap、ResourceBarrier、ExecuteIndirect） | `rhi/core`、D3D12 SDK |
| `rhi/backends/metal` | Metal 实现（Argument Buffer、Hazard Tracking、CommandBuffer） | `rhi/core`、Metal SDK |
| `rhi/backends/null` | 空后端与契约/IR 校验验证引擎 | `rhi/core` |
| `rhi/platform` | WSI 表面与窗口宿主桥接（受控泄漏唯一出口，不耦合后端私有实现） | `rhi/core` + 平台 SDK |
| `renderer/graph` | Render Graph（Pass DAG 构建、队列感知重叠调度、死通道裁剪、纹理/缓冲/加速结构自动屏障与瞬态别名） | `rhi/core` |
| `renderer/passes` | 场景渲染、Bindless PBR、光追阴影/AO、GPU-Driven `IndirectDrawDispatcher`、`R-03` `MeshletPass` 与自绘 HUD 通道 | `renderer/graph`、`rhi/core` |

> 目录组织约定：遵循 `RHI v1.1`（`Q-156`）模块化就近布局，RHI 核心与后端采用 `.h`/`.cpp` 同目录存放，渲染器通过统一包含路径接入 `rhi/core`，由 CI 静态扫描保证物理边界。

### 2.2 禁止事项

- **严禁原生 API 渗透**：`renderer/` 与 `rhi/core/` 中禁止出现 `Vk*`、`ID3D12*`、`MTL*`、原生头文件包含或受控泄漏接口调用。
- **严禁 RHI 反向依赖**：RHI 及其后端实现不得引用或回调任何场景节点、材质实例、相机或 Render Graph 数据结构。
- **严禁跨线程共享录制中的命令缓冲**：同一个 `CommandList` / `SecondaryCommandList` 在录制期间只能归属单一工作线程。
- **严禁在 RHI 中隐式重编译着色器**：RHI 只消费目标平台字节码（SPIR-V / DXIL / MSL），禁止在渲染循环内隐式做跨语言转译。
- **严禁绕过池化与延迟回收**：禁止在帧中间接调用原生释放函数销毁仍在 GPU 队列在飞（In-Flight）中的缓冲、纹理或描述符集。

### 2.3 跨后端差异隔离与受控边界

| 机制 | 跨后端差异处理方式 | 边界约束 |
| --- | --- | --- |
| 能力查询（`Caps`） | 后端填充硬件能力位（Compute、Bindless、IndirectDraw、RayTracing/RayQuery、MeshShader/TaskShader 等） | 渲染器按 `Caps` 分支选择高阶路径或优雅回退路径 |
| 着色器字节码格式 | 通过 `Caps.shaderLanguage` 声明 SPIR-V / DXIL / MSL | 上层着色器系统按格式分发已编译字节码 |
| 描述符与绑定模型 | 后端封装 DescriptorHeap / DescriptorSet / ArgumentBuffer 差异 | 上层统一操作 `BindingLayout`、`BindingSet` 与 `BindlessHeap` |
| 状态转换与屏障 | 统一 `ResourceState` 与 `BarrierDesc`（覆盖 Buffer/Texture/AccelerationStructure） | 由后端翻译为原生屏障或在 Metal 自动追踪下折叠 |
| 平台扩展与工具集成 | 仅在 `rhi/platform` 与 `rhi/tools` 允许受控泄漏接口 | CI 脚本（`scripts/ci_check.py`）对通用层强制拦截 |

---

## 3. 核心抽象

### 3.1 对象总览

| 对象 | 所属层级 | 职责 | 关键约束 |
| --- | --- | --- | --- |
| `Device` | RHI | 资源创建工厂、能力查询、队列管理与统一回收中心 | 线程安全创建资源；显式 `WaitIdle` + `Shutdown` |
| `CommandContext` / 管理器 | RHI / Renderer | 每线程/每帧槽独占的命令缓冲分配与录制上下文 | 内部维护持久化命令池；线程独占不加锁 |
| `CommandList`（Primary / Secondary） | RHI | 录制绘制、计算、光追、网格着色、传输与屏障命令的容器 | 严格状态机（`ReadyForBegin` / `InsideRenderPass` / `Submitted`） |
| `Queue` | RHI | 接收已完成录制的命令列表并提交 GPU 执行 | 提交串行化；产出单调 `SubmissionToken` |
| `ResourcePool`（Buffer / Texture / Fence） | RHI | GPU 资源与同步原语的池化复用与按水位延迟回收 | 优先从池复用；帧末按队列完成水位释放 |
| `DescriptorCache` | RHI | 缓存并复用描述符集/堆槽位，支持按阶段（Vertex/Pixel）拆分 | 绑定摘要命中直接复用；避免逐帧全量重写 |
| `BarrierBatcher` | RHI | 在提交期或 Render Graph 编译期合并相邻状态转换并消除冗余屏障 | 合并同阶段写屏障；写后写（UAV/AS）不得省略 |
| `RenderGraph`（帧图） | Renderer | 声明 Pass 对纹理/缓冲/加速结构的读写依赖，推导拓扑顺序、资源寿命与屏障 | 编译后产出执行计划，支持 `BindlessHeap` 注入与多线程并行录制 |
| `IndirectDrawDispatcher` | Renderer | 组织 GPU-Driven 剔除 Compute Pass 与 `DrawIndexedIndirect` 参数缓冲 | 依赖 `Caps.indirectDraw` 与 `Caps.computeShader` |
| `MeshletPass`（`R-03`） | Renderer | 组织 Async Compute 粗粒度分片 + Task 32 线程细粒度视锥剔除 + Mesh 几何生成 | 依赖 `Caps.meshShader && Caps.taskShader`；不支持时自动回退 |
| `SceneRenderer` | Renderer | 端到端多通道场景渲染器（Bindless PBR、动态 TLAS `RayQuery` 阴影/AO、`MeshletPass`、HUD） | 仅依赖 `rhi/core`；帧内零 `WaitIdle`；按 `Caps` 自动降级 |

### 3.2 命令缓冲状态机模型

```cpp
namespace rhi {

enum class CommandListLevel : uint32_t {
    Primary = 0,    // 可直接提交至 Queue::Submit，可开启/结束 RenderPass 并执行 Secondary
    Secondary = 1,  // 仅用于多线程并行录制，由 Primary::ExecuteSecondary 按序汇入
};

enum class CommandListState : uint32_t {
    ReadyForBegin = 0,      // 初始态或 Reset 后的就绪态（对应 RHI v1.1 Initial）
    Recording,              // 已 Begin，位于 RenderPass 之外，可录制传输/计算/屏障命令
    InsideRenderPass,       // 已 BeginRenderPass，仅允许绑定图形管线、资源与 Draw 调用
    Executable,             // 已 End，录制完成产出不可变 IR，等待提交
    Submitted,              // 已提交至 Queue，在对应 SubmissionToken 完成前禁止 Reset 或销毁
};

}
```

规则：

1. `ReadyForBegin` 仅允许调用 `Begin()`；处于 `InsideRenderPass` 时禁止直接调用 `End()`、`Reset()`、传输命令或计算派发，必须先 `EndRenderPass()` 回到 `Recording`。
2. `Secondary` 命令列表在继承主通道附件格式与渲染区域的前提下，可直接进入 `InsideRenderPass` 状态进行多线程并行录制，但禁止嵌套调用其他 `Secondary` 或跨通道操作。
3. 同一帧中，各工作线程通过各自的 `CommandContext` 获取并录制独立的 `CommandList`；提交阶段由主线程将多个命令列表按渲染通道顺序统一提交给 `Queue::Submit`。
4. 进入 `Submitted` 状态的命令列表必须等到其关联 `SubmissionToken` 完成后，才允许随池重置（`Reset`）并回流到可用命令缓冲池。

### 3.3 资源池化与描述符缓存约定

- **GPU 资源池化**：Buffer、Texture 与内部 Fence/Semaphore 均按“描述签名（尺寸、格式、用途、内存类型）+ 帧内空闲水位”入池；分配请求优先命中空闲池，减少驱动 `vkAllocateMemory` / `CreateCommittedResource` 开销。
- **帧内切片与瞬态复用**：对于生命周期仅跨若干 Pass 的帧内临时附件与缓冲区，由上层 Render Graph 给出 `[firstUse, lastUse]` 区间，交给 RHI 的 `TransientResourcePool` 进行显存别名复用。
- **描述符缓存与按阶段拆分**：
  - 将资源绑定集按频率（全局/帧级、材质级、对象级）与着色器阶段（如 `Vertex` 与 `Fragment/Pixel` 拆分为独立描述符布局/槽位）隔离，避免修改片元纹理时触发顶点常量描述符重写。
  - 在 Vulkan 后端维护带哈希摘要的描述符集缓存与多代 `VkDescriptorPool` 轮转池；在 D3D12 后端维护在线着色器可见 Descriptor Heap 环形区与离线 CPU 描述符缓存拷贝机制。

### 3.4 Render Graph 与 GPU 驱动渲染边界

- **Render Graph 位于 Renderer 层**：Render Graph 接收高层渲染通道描述（支持瞬态/外部纹理、缓冲及外部 `AccelerationStructure` 导入与帧级 `BindlessHeap` 注入），解析出资源读写依赖图（DAG），裁剪死通道（Dead Pass），计算每个瞬态资源的精确生存区间，并在执行阶段将推导出的资源状态转换批处理为 RHI 屏障调用。
- **GPU-Driven Rendering 路径**：提供传统与现代两条统一抽象路径——传统路径通过 Compute 剔除通道生成 `DrawIndexedIndirect` 参数及绘制计数；`R-03` Meshlet 路径通过 Async Compute 粗粒度分片产出 `DispatchMeshIndirect` 参数，并由 Task Shader 32 线程细粒度视锥剔除驱动 Mesh Shader 簇化生成几何；两者均由 `Caps` 驱动并在受限设备上无错回退至 CPU 视锥剔除。

---

## 4. 接口设计草案（C++ 风格伪代码）

### 4.0 上下文与持久化命令管理器

每个渲染线程或异步任务上下文持有一个独立的 `CommandContext`（或 `CommandManager`），封装命令缓冲池分配、帧槽切换与并行录制入口：

```cpp
namespace rhi {

struct CommandPoolDesc {
    QueueType queueType = QueueType::Graphics;
    CommandListLevel level = CommandListLevel::Primary;
    AutomaticBarrierMode automaticBarriers = AutomaticBarrierMode::Inherit;
    uint32_t initialCapacity = 4;
    const char* debugName = nullptr;
};

class CommandContext {
public:
    virtual ~CommandContext() = default;

    // 帧开始时回收已完成 SubmissionToken 的命令列表，准备本帧可用槽位
    [[nodiscard]] virtual Result BeginFrame(uint64_t frameIndex) = 0;

    // 从持久化池中分配或复用一个处于 ReadyForBegin 状态的 CommandList
    [[nodiscard]] virtual Result AcquireCommandList(const CommandListDesc& desc,
                                                    Handle<CommandList>& out) = 0;

    // 分配用于 RenderPass 内多线程并行录制的次级命令列表
    [[nodiscard]] virtual Result AcquireSecondaryCommandList(
        const RenderPassInheritanceDesc& inheritance,
        Handle<CommandList>& out) = 0;

    // 将本上下文录制完成的命令列表归还待提交列表，并绑定完成水位
    [[nodiscard]] virtual Result FinalizeAndTrack(Handle<CommandList> cmd,
                                                  const SubmissionToken& token) = 0;
};

}
```

规则：

- `CommandContext` 由调用方按线程或任务槽位独占使用，内部无需跨线程互斥锁，最大化录制吞吐。
- 池化命令列表在归还后不会立即销毁原生 `VkCommandBuffer` / `ID3D12GraphicsCommandList`，而是等待 `token` 完成后在 `BeginFrame` 批量 `Reset` 复用。
- 若池中所有命令列表均处于 `Submitted`（未完成）状态，允许按受控步长动态扩容，并在 `Stats` 中记录 `commandListPoolMisses` 供性能调优观测。

### 4.1 并行录制与次级命令缓冲

```cpp
namespace rhi {

struct RenderPassInheritanceDesc {
    std::span<const Format> colorFormats;
    Format depthStencilFormat = Format::Undefined;
    uint32_t sampleCount = 1;
    bool depthReadOnly = false;
    Rect renderArea{};
};

class CommandList {
public:
    // 状态查询（ReadyForBegin / Recording / InsideRenderPass / Executable / Submitted）
    virtual CommandListState GetState() const = 0;
    virtual CommandListLevel GetLevel() const = 0;

    // 仅 Primary：在 RenderPass 内按序调度多个工作线程录制完成的 Secondary CommandList
    virtual void ExecuteSecondary(std::span<CommandList* const> secondaries) = 0;

    // GPU-Driven 间接绘制、间接计算与 Mesh Shader 派发（详见 RHI v1.2 4.3）
    virtual void DrawIndirect(Handle<Buffer> args, uint64_t offset,
                              uint32_t drawCount, uint32_t stride) = 0;
    virtual void DrawIndexedIndirect(Handle<Buffer> args, uint64_t offset,
                                     uint32_t drawCount, uint32_t stride) = 0;
    virtual void DispatchIndirect(Handle<Buffer> args, uint64_t offset) = 0;
    virtual void DispatchMesh(uint32_t x, uint32_t y, uint32_t z) = 0;
    virtual void DispatchMeshIndirect(Handle<Buffer> args, uint64_t offset) = 0;
};

}
```

规则：

- `ExecuteSecondary` 仅允许在 `Primary` 且处于 `InsideRenderPass` 状态下调用；传入未 `End()` 或 `RenderPassInheritanceDesc` 与当前通道附件格式/`sampleCount` 不匹配的 `Secondary` 时，提交期必须拒绝并返回 `ValidationFailed`。
- 工作线程录制 `Secondary` 期间不得隐式修改所属 `Primary` 的绑定状态；每个 `Secondary` 进入时动态状态（视口/裁剪）按通道 `renderArea` 初始化，绑定点独立。
- 若底层后端（如部分移动端平台或未启用 Secondary 继承扩展）不支持硬件级次级命令缓冲（`Caps.secondaryCommandLists == false`），后端应在 `Secondary` 录制期记录 RHI IR，并在 `ExecuteSecondary` 时于主命令缓冲内按序重放翻译。

### 4.2 描述符缓存与按阶段拆分绑定模型

```cpp
namespace rhi {

struct DescriptorCacheStats {
    uint64_t cacheHits = 0;
    uint64_t cacheMisses = 0;
    uint64_t activePools = 0;
    uint64_t allocatedSets = 0;
};

// 按着色器阶段与更新频率拆分的绑定布局约定（对应 RHI v1.1 4.7）
struct StageSplitBindingHint {
    ShaderStageFlags stageMask = ShaderStageFlags::AllGraphics;
    uint32_t setSlot = 0;          // 0: 帧全局, 1: Pass级, 2: Vertex阶段, 3: Fragment阶段
    bool allowCachedReuse = true;  // 命中相同资源版本摘要时跳过后端 Descriptor 更新
};

class DescriptorCache {
public:
    virtual ~DescriptorCache() = default;

    // 根据 BindingLayout 与绑定项摘要查找或分配缓存的后端描述符集
    [[nodiscard]] virtual Result AcquireOrUpdateSet(const BindingSetDesc& desc,
                                                    uint64_t contentHash,
                                                    Handle<BindingSet>& out) = 0;

    // 推进帧槽；安全回收已超过帧生命周期且无 GPU 引用的临时描述符集
    virtual void CollectExpiredSets(uint64_t completedFrameIndex) = 0;
    virtual DescriptorCacheStats GetCacheStats() const = 0;
};

}
```

规则：

- 推荐按**更新频率 + 着色器阶段**分离 Set 槽位（例如将 Vertex 变换矩阵/蒙皮参数与 Fragment 材质贴图拆为独立 `BindingSet`），避免材质局部更新引发全局描述符重新写入与缓存抖动。
- `BindingSet` 对上层保持不可变（`C-07`）；缓存命中仅发生在输入资源句柄代际、偏移、范围与布局完全一致的情况下。
- 在 Vulkan 后端下，当某 `VkDescriptorPool` 发生 `VK_ERROR_OUT_OF_POOL_MEMORY` 时，描述符缓存管理器必须自动分配新池并将旧池挂入队列水位安全链表，不得向渲染器抛错。

### 4.3 资源池化与帧内复用接口

```cpp
namespace rhi {

struct PooledResourceDesc {
    bool isTexture = false;
    BufferDesc bufferDesc{};
    TextureDesc textureDesc{};
    uint64_t reuseCooldownFrames = 2;  // 至少等待对应队列 token 完成后才允许再次出池
};

class ResourcePool {
public:
    virtual ~ResourcePool() = default;

    [[nodiscard]] virtual Result AcquireBuffer(const BufferDesc& desc, Handle<Buffer>& out) = 0;
    [[nodiscard]] virtual Result AcquireTexture(const TextureDesc& desc, Handle<Texture>& out) = 0;

    // 归还资源至池中（携带最近使用提交 token，未完成前不得被后续请求分配）
    virtual void ReleaseBuffer(Handle<Buffer> buf, std::span<const SubmissionToken> uses) = 0;
    virtual void ReleaseTexture(Handle<Texture> tex, std::span<const SubmissionToken> uses) = 0;

    // 帧边界回收超时未使用的冷资源以释放显存峰值
    virtual void TrimUnused(uint32_t maxIdleFrames) = 0;
};

}
```

规则：

- 从 `ResourcePool` 借出的资源在逻辑上视为全新占用，其初始状态由调用方或自动屏障表重置，禁止依赖上一次使用者残留的像素或缓冲内容（同 `C-37`）。
- 归还资源时必须严格校验全部关联队列的 `SubmissionToken` 完成状态，禁止仅凭帧号整数相减提前复用。

### 4.4 Render Graph（帧图）高层接口（Renderer 层）

Render Graph 位于 `renderer/graph/`，作为高层调度器连接材质/场景/光追 Pass 与底层 RHI：

```cpp
namespace renderer::graph {

enum class ResourceAccess : uint32_t {
    ReadSampled,
    ReadUniform,
    ReadStorage,
    ReadVertex,
    ReadIndex,
    ReadIndirectArgs,
    ReadAccelerationStructure,
    WriteRenderTarget,
    WriteDepthStencil,
    ReadDepthStencil,
    WriteStorage,
    ReadWriteStorage,
    WriteAccelerationStructure,
    CopySrc,
    CopyDst,
};

struct PassResourceUsage {
    uint32_t virtualResourceId = 0;
    ResourceAccess access = ResourceAccess::ReadSampled;
    rhi::TextureSubresourceRange range{};
};

class RenderGraphPassResources {
public:
    rhi::Handle<rhi::Texture> GetTexture(uint32_t virtualResourceId) const;
    rhi::Handle<rhi::TextureView> GetTextureView(uint32_t virtualResourceId) const;
    rhi::Handle<rhi::Buffer> GetBuffer(uint32_t virtualResourceId) const;
    rhi::Handle<rhi::AccelerationStructure> GetAccelerationStructure(
        uint32_t virtualResourceId) const;
    rhi::Handle<rhi::BindlessHeap> GetBindlessHeap() const noexcept;
};

class RenderGraphBuilder {
public:
    virtual uint32_t CreateTransientTexture(const rhi::TextureDesc& desc) = 0;
    virtual uint32_t CreateTransientBuffer(const rhi::BufferDesc& desc) = 0;
    virtual uint32_t ImportExternalTexture(rhi::Handle<rhi::Texture> tex,
                                           rhi::ResourceState initialState,
                                           rhi::ResourceState finalState) = 0;
    virtual uint32_t ImportExternalBuffer(rhi::Handle<rhi::Buffer> buf,
                                          rhi::ResourceState initialState,
                                          rhi::ResourceState finalState) = 0;
    virtual uint32_t ImportExternalAccelerationStructure(
        rhi::Handle<rhi::AccelerationStructure> as, rhi::ResourceState initialState,
        rhi::ResourceState finalState) = 0;
    virtual uint32_t ImportSwapChainImage(rhi::Handle<rhi::SwapChain> swapChain,
                                          rhi::Handle<rhi::Texture> backbufferTex,
                                          uint32_t imageIndex,
                                          const rhi::SubmissionToken& imageReadyToken = {}) = 0;
    virtual void AddPass(
        const char* name, rhi::QueueType queue, std::span<const PassResourceUsage> usages,
        std::function<void(rhi::CommandList&, const RenderGraphPassResources&)> recordFn,
        bool hasSideEffects = false) = 0;
};

class RenderGraph final : public RenderGraphBuilder {
public:
    // 注册本帧供各 Pass 共用的全局 BindlessHeap 句柄
    void SetBindlessHeap(rhi::Handle<rhi::BindlessHeap> heap) noexcept;

    // 1. 裁剪无输出贡献的死 Pass；2. R-01 队列感知拓扑排序；3. 计算瞬态寿命；4. 生成屏障与精确跨队列等待计划
    [[nodiscard]] rhi::Result Compile(rhi::Device& device);

    // 单上下文或多工作线程并行录制各 Pass，主线程按编译拓扑序统一提交
    [[nodiscard]] rhi::Result Execute(rhi::Device& device, rhi::CommandContext& ctx,
                                      rhi::SubmissionToken* outLastToken = nullptr);
    [[nodiscard]] rhi::Result ExecuteParallel(
        rhi::Device& device, std::span<rhi::CommandContext* const> contexts,
        rhi::SubmissionToken* outLastToken = nullptr);
};

}
```

规则：

- `RenderGraph::Compile` 阶段完成所有图依赖分析、死通道剔除与瞬态资源生命周期区间 `[firstUse, lastUse]` 计算，并在 `Execute` 前通过 `rhi::TransientResourcePool::DeclarePasses` 声明总通道数。
- 对跨队列依赖（如 Async Compute 剔除写缓冲后交给 Graphics 读取，或 Graphics 构建/更新 TLAS 后交给 Compute `RayQuery` 读取），Render Graph 自动拆分提交批次，通过 `Queue::Submit` 的 `waitTokens` 注入跨队列同步信号，并在上游队列插入跨队列兼容的 `postBarriers`。
- `WriteAccelerationStructure` 必须声明在 `QueueType::Graphics` 队列上；连续两次 `WriteAccelerationStructure`（如 Build 后接 Update）强制生成 `WAW` 同步屏障，且外部导入的 `AccelerationStructure` 与外部纹理/缓冲同样遵守帧末 `finalState` 闭合契约（`C-09`）。
- 帧图生成的所有状态转换由显式 `ResourceBarriers` 批处理下发，录制 `CommandList` 显式配置为 `AutomaticBarrierMode::Disabled`。

### 4.5 GPU 驱动渲染（GPU-Driven）与 `R-03` Meshlet 通道抽象（Renderer 层）

```cpp
namespace renderer::gpu_driven {

struct alignas(16) DrawIndexedIndirectCmd {
    uint32_t indexCount = 0;
    uint32_t instanceCount = 0;
    uint32_t firstIndex = 0;
    int32_t vertexOffset = 0;
    uint32_t firstInstance = 0;
};

struct GpuCullDispatchDesc {
    rhi::Handle<rhi::Buffer> instanceDataBuffer;   // ReadOnly Storage
    rhi::Handle<rhi::Buffer> drawArgsOutputBuffer; // Storage | Indirect (接收 Compute 剔除结果)
    rhi::Handle<rhi::Buffer> drawCountBuffer;      // Storage | Indirect (可选 MultiDrawIndirectCount)
    uint32_t maxDrawCount = 0;
    bool useMultiDrawIndirectCount = false;
};

}

namespace renderer::passes {

// R-03: 两级 GPU-Driven Task + Mesh 渲染通道（Async Compute 粗剔除 + Task 32 线程细剔除 + Mesh 簇化输出）
class MeshletPass {
public:
    [[nodiscard]] rhi::Result Initialize(
        rhi::Device& device, rhi::Format hdrFormat, rhi::Format depthFormat,
        rhi::Handle<rhi::BindingLayout> set0FrameBL,
        rhi::Handle<rhi::BindingLayout> set1ShadingBL,
        rhi::Handle<rhi::BindingLayout> set2BindlessBL,
        rhi::Handle<rhi::Shader> litFragmentShader, bool forceFallback = false);

    [[nodiscard]] rhi::Result RecordPrepareIndirectPass(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> frustumUbo, rhi::Handle<rhi::Buffer> instanceBuffer,
        rhi::Handle<rhi::Buffer> outDispatchArgsBuffer, uint32_t slice0Start,
        uint32_t slice0Count, uint32_t slice1Start, uint32_t slice1Count,
        uint32_t fullCount) const;

    void RecordDepthSlice(rhi::CommandList& cmd, rhi::Handle<rhi::BindingSet> set0,
                          uint32_t firstInstance, uint32_t instanceCount,
                          bool disableTaskFrustumCull = false) const;

    void RecordOpaqueSlice(rhi::CommandList& cmd, rhi::Handle<rhi::BindingSet> set0,
                           rhi::Handle<rhi::BindingSet> set1,
                           rhi::Handle<rhi::BindlessHeap> bindlessHeap,
                           uint32_t firstInstance, uint32_t instanceCount,
                           rhi::Handle<rhi::Buffer> indirectArgsBuffer = {},
                           uint64_t indirectByteOffset = 0) const;
};

}
```

规则：

- 传统 GPU 驱动管线前置要求检查 `Caps.computeShader && Caps.indirectDraw`；`R-03` `MeshletPass` 前置要求检查 `Caps.meshShader && Caps.taskShader`（间接网格派发额外检查 `Caps.meshShaderIndirect`）。不支持的硬件上层必须自动回退至传统 `DrawIndexedIndirect` 或 CPU 视锥剔除 + 常规合批 `DrawIndexed` 路径。
- `drawArgsOutputBuffer` / `outDispatchArgsBuffer` 必须同时声明 `BufferUsage::Storage | BufferUsage::Indirect`，并在 Compute 剔除通道写入后经过显式或自动 `StorageWrite → IndirectArgument` 屏障转换方可绑定到绘制或 `DispatchMeshIndirect` 命令。

---

## 5. 关键机制设计

### 5.1 命令上下文与多线程并行录制

```
工作线程 0 (Context 0) ─► Secondary CL (Shadow Pass 分片 0) ──┐
工作线程 1 (Context 1) ─► Secondary CL (Shadow Pass 分片 1) ──┼─► 主线程 Primary CL::ExecuteSecondary
工作线程 2 (Context 2) ─► Primary CL (Compute Culling Pass)  ──┘          │
                                                                           ▼
                                                          Queue::Submit([ComputeCL, MainRenderCL], &token)
```

1. **线程零竞争录制**：每个工作线程独占一个 `CommandContext`，在帧开始时通过 `BeginFrame` 批量回收已完成的命令缓冲。录制过程中不访问全局状态表，仅写入线程局部 IR 与线程局部命令缓冲。
2. **有序提交**：多线程可乱序完成录制，但所有命令列表必须按 Render Graph 拓扑序或渲染通道预设顺序交给主线程汇入 `Queue::Submit`，保证 GPU 执行与帧内状态演化完全确定。
3. **跨后端兼容回退**：在原生支持次级命令缓冲的后端（Vulkan `VK_COMMAND_BUFFER_LEVEL_SECONDARY`、D3D12 Bundle/多 CommandList 拼接）上直接映射原生并行能力；在不支持原生 Secondary 的后端（如 Metal 或受限驱动）上由 RHI IR 层在 `ExecuteSecondary` 时展开，对上层透明。

### 5.2 两阶段资源状态与跨 API 屏障翻译

| RHI 抽象状态 | DX12 映射 | Vulkan 映射（Sync2） | Metal 映射 |
| --- | --- | --- | --- |
| `CopySrc` | `D3D12_RESOURCE_STATE_COPY_SOURCE` | `TRANSFER_READ` + `TRANSFER_SRC_OPTIMAL` | 自动 Hazard Tracking |
| `CopyDst` | `D3D12_RESOURCE_STATE_COPY_DEST` | `TRANSFER_WRITE` + `TRANSFER_DST_OPTIMAL` | 自动 Hazard Tracking |
| `ShaderRead` | `PIXEL_SHADER_RESOURCE \| NON_PIXEL_SHADER_RESOURCE` | `SHADER_READ` + `SHADER_READ_ONLY_OPTIMAL` | `useResource(..., Read)` |
| `StorageWrite` | `D3D12_RESOURCE_STATE_UNORDERED_ACCESS` | `SHADER_WRITE` + `GENERAL` | `useResource(..., Write)` + `MTLBarrier` |
| `RenderTarget` | `D3D12_RESOURCE_STATE_RENDER_TARGET` | `COLOR_ATTACHMENT_WRITE` + `COLOR_ATTACHMENT_OPTIMAL` | RenderPassDescriptor |
| `DepthWrite` | `D3D12_RESOURCE_STATE_DEPTH_WRITE` | `DEPTH_STENCIL_ATTACHMENT_WRITE` + `OPTIMAL` | RenderPassDescriptor |
| `IndirectArgument` | `D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT` | `INDIRECT_COMMAND_READ` | 自动 Hazard Tracking |
| `AccelerationStructureWrite` | `D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE` | `ACCELERATION_STRUCTURE_BUILD` + `AS_WRITE` | `MTLAccelerationStructure` Build |
| `AccelerationStructureRead` | `D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE` | `RAY_TRACING_SHADER \| COMPUTE_SHADER` + `AS_READ` | `useResource(..., Read)` |

关键机制：

- **自动批合并**：在 `Queue::Submit`（自动模式）或 `RenderGraph::Compile`（帧图模式）期间，对同一命令批次内多个相邻资源的屏障请求合并为单次 `vkCmdPipelineBarrier2` / `ResourceBarrier` 批调用，减少驱动校验开销。
- **写后写（UAV / AS）强同步**：对于连续的 `StorageWrite`、`StorageReadWrite`、`AccelerationStructureWrite`、`CopyDst`，即使前后 `ResourceState` 枚举相同，也必须发射 Execution + Memory / UAV 屏障（`C-48`），防止计算或加速结构更新管线数据冒险。

### 5.3 描述符缓存与更新瓶颈消除

历史上（如早期 Unreal RHI 在 Vulkan 下的经验），如果每次绘制前都动态分配并重写整个 `VkDescriptorSet`，会导致极高的 CPU 驱动开销与池碎片化。本架构采用三级优化策略：

1. **按更新频率与着色器阶段拆分 Set**：
   - **经典模式**：`Set 0`（仅 Vertex 阶段可见的帧级相机 UBO + 常驻实例 SSBO）与 `Set 1`（仅 Fragment 阶段可见的材质贴图 + 采样器）独立缓存复用。
   - **高阶 PBR / Meshlet 模式**：`Set 0`（Frame UBO 含 `viewProj`/`invViewProj`/Bindless 槽位元数据 + Instance SSBO，对 Vertex/Fragment/Task/Mesh 可见）、`Set 1`（Pass 级 `ShadowAoMask` + 回退 Albedo + Sampler）与 `Set 2`（专用 `BindlessTable`，由 `SetBindlessHeap(2, 0, heap)` 绑定）。
2. **内容摘要缓存（Content-Hash Caching）**：`DescriptorCache` 对 `BindingSetDesc` 中的资源句柄（含代际、Buffer/TextureView/Sampler/AccelerationStructure）、范围与布局计算 64 位哈希，命中缓存直接绑定既有后端描述符集/表，跳过 `vkUpdateDescriptorSets` 或 `CopyDescriptors`。
3. **Bindless 多材质 PBR 路径**：当 `Caps.bindless == true` 时，多套程序化/美术 PBR 贴图（Albedo + Metallic-Roughness-Emissive）与材质参数表 SSBO 统一迁入 `BindlessHeap`，片元着色器按 `materialId` 经 `nonuniformEXT` 动态索引执行 Cook-Torrance GGX 微表面光照，彻底消除 Draw 粒度的材质描述符切换。

### 5.4 Render Graph（帧图）编译与资源别名流程

```
[注册 Pass & 读写依赖（Texture / Buffer / AccelerationStructure + BindlessHeap）]
        │
        ▼
[反向可达性裁剪死 Pass]
        │
        ▼
[R-01 跨队列深度分层拓扑排序 & 合并同队列连续 Pass]
        │
        ▼
[推导每个虚拟资源的 [firstUse, lastUse]、WAW 强同步与跨队列 postBarriers]
        │
        ▼
[映射到 RHI TransientResourcePool 内存别名 + 插入最小批合并屏障]
        │
        ▼
[分发各 Pass 至工作线程 CommandContext 并行录制 → 按拓扑批次 Submit]
```

- **生命周期与别名安全**：Render Graph 确保只有寿命区间 `[firstUse, lastUse]` 严格不相交的瞬态资源才会通过 `TransientResourcePool` 共享物理内存，且首次使用强制 `LoadOp::Clear` 或 `DontCare`（禁止 `LoadOp::Load`）。
- **外部导入资源闭合**：通过 `ImportExternalTexture` / `ImportExternalBuffer` / `ImportExternalAccelerationStructure` / `ImportSwapChainImage` 导入的外部资源（如 SwapChain Backbuffer、动态 TLAS 或历史帧缓冲），帧图在首尾分别验证 `initialState` 与自动过渡至 `finalState`（如 `Present` 或 `AccelerationStructureRead`）。

### 5.5 GPU 驱动渲染（GPU-Driven / `R-03` Meshlet）与混合光追阴影数据流

1. **场景数据常驻 GPU**：网格几何（Vertex/Index）与实例属性（Transform/包围球/MaterialId）在资源加载期常驻 `GpuOnly` 缓冲。
2. **传统 Compute + Indirect 路径**：Async Compute 剔除通道与 `DepthPrepass` 零依赖并行重叠，写入 `DrawIndexedIndirectCmd` 后经 `StorageWrite → IndirectArgument` 屏障驱动主着色通道 `DrawIndexedIndirect`。
3. **`R-03` 两级 GPU-Driven Meshlet 路径**：
   - 第 1 级（Async Compute）：`MeshletPrepareIndirect` 与前置图形通道并行重叠，计算分片可见性并填充 `DispatchMeshIndirect` 参数。
   - 第 2 级（Task + Mesh）：32 线程 `Task` 着色器逐实例执行包围球视锥剔除并通过 `EmitMeshTasksEXT` 紧凑发射可见簇，`Mesh` 着色器簇化输出顶点与三角形，无缝接入 `DepthPrepass` 与多线程 `Secondary` 主着色通道。
4. **动态 BLAS/TLAS + `RayQuery` 混合阴影/AO 通道**：初始化期构建静态单元网格 BLAS 并转换为 `AccelerationStructureRead`；每帧在 `RenderGraph` 内执行 `TlasBuildUpdatePass`（首帧 `Build`，后续帧动态 `Update` 64B 实例 TLAS），随后 `RayQueryShadowPass` 读取 `DepthPrepass` 深度与动态 TLAS，经 `invViewProj` 重建世界坐标并发射太阳阴影射线与半球 AO 射线，将结果写入屏幕空间阴影/AO 掩码供主着色 PBR 采样。

### 5.6 生命周期矩阵

| 对象 | 创建者 | 回收机制 | 延迟回收依据 |
| --- | --- | --- | --- |
| `CommandContext` | 渲染线程/系统 | 线程退出或帧系统销毁 | 所属全部命令缓冲对应 `SubmissionToken` 完成 |
| `CommandList`（池化） | `CommandContext` | 归还命令池，`Shutdown` 时销毁 | 关联提交的 `SubmissionToken` 完成 |
| `DescriptorSet`（缓存） | `DescriptorCache` | 帧槽淘汰或池轮转重建 | 引用它的最近帧/提交水位完成 |
| `PooledResource` | `ResourcePool` | 归还空闲池，超时冷裁剪 | 所有使用队列的 `SubmissionToken` 均完成 |
| `RenderGraph` 编译产物 | `RenderGraph` | 每帧重建或拓扑不变时缓存复用 | 帧内瞬态资源在 `EndFrame` 时统一失效 |

### 5.7 线程安全矩阵

| 模块/操作 | 线程安全 | 说明 |
| --- | --- | --- |
| `CommandContext` 实例操作 | 否 | 严格归属单一线程或任务切片 |
| `CommandList` / `Secondary` 录制 | 否 | 单线程独占录制 |
| `DescriptorCache`（全局池查找） | 是 | 分片读写锁或线程局部二级缓存 |
| `ResourcePool::Acquire/Release` | 是 | 内部池化表加锁 |
| `Queue::Submit` | 是 | 内部串行化；调用方控制提交顺序 |
| `RenderGraph::AddPass / Compile` | 否 | 由主调度线程构建和编译 DAG |
| `RenderGraph::Execute`（Pass 录制） | 是（多 Pass） | 各个独立 Pass 可分发至不同线程的 `CommandContext` 并行录制 |

---

## 6. 接口契约矩阵

| 编号 | 契约 | 要求 | 验证方式 |
| --- | --- | --- | --- |
| C-01 | 分层隔离：上层渲染器与 Render Graph 禁止包含或调用后端原生类型/接口 | 强制 | CI 正则扫描（`scripts/ci_check.py`） |
| C-02 | “薄”封装边界：RHI 层禁止反向依赖场景、材质或 Render Graph 调度逻辑 | 强制 | 模块依赖扫描与架构评审 |
| C-03 | 命令缓冲状态机：非法状态下录制或 `End`/`Reset` 必须返回明确错误码 | 强制 | 状态机负例单测 |
| C-04 | 并行录制安全：多个 `CommandContext` 并发录制无共享可变状态竞争 | 强制 | TSan 多线程压力测试 |
| C-05 | 池化命令列表回收：处于 `Submitted` 未完成的 `CommandList` 禁止 `Reset` 或复用 | 强制 | 水位滞后注入单测 |
| C-06 | 描述符阶段拆分与缓存：相同资源/布局绑定命中缓存时不重复写入后端描述符 | 推荐 | `DescriptorCacheStats` 命中率回归测试 |
| C-07 | 两阶段屏障正确性：自动屏障与 Render Graph 推导屏障在验证层下零错误 | 强制 | Vulkan Validation Layer / D3D12 Debug Layer 校验 |
| C-08 | 写后写（UAV / CopyDst / `AccelerationStructureWrite`）同步不得被状态相等折叠省略 | 强制 | 屏障序列与 AS WAW 断言测试 |
| C-09 | Render Graph 死通道剔除不破坏外部纹理/缓冲/加速结构的 `finalState` 闭合 | 强制 | 帧图编译单测 |
| C-10 | 瞬态资源生命周期区间不重叠才允许别名复用，且禁止依赖旧内容 | 强制 | 瞬态别名冲突检测测试 |
| C-11 | GPU-Driven 剔除与间接绘制/`DispatchMeshIndirect` 前必须存在有效 `StorageWrite → IndirectArgument` 屏障 | 强制 | GPU 同步测试与 Compute/Indirect/Meshlet 端到端测试 |
| C-12 | 能力驱动回退：`Caps.computeShader`/`indirectDraw`/`bindless`/`rayTracing`/`rayQuery`/`meshShader`/`taskShader` 为 `false` 时上层可无缝切换回退路径 | 强制 | 能力覆写（Caps Override）回退测试 |

---

## 7. 验收标准

### 7.1 功能验收

- 上层渲染器（`MinimalRenderer` 与 `SceneRenderer`）在 Null 与 Vulkan 后端之间切换时零业务代码修改。
- 多个工作线程通过独立 `CommandContext` 并行录制主/次级命令列表，提交后的渲染输出逐像素确定。
- 启停自动屏障或切换至 Render Graph 推导屏障（含 `AccelerationStructure` 构建/更新与跨队列转换）时，Vulkan/D3D12 验证层均无同步错误或布局竞争警告。
- 描述符缓存与资源池在稳态帧运行期间无每帧新增堆分配，资源复用率符合预期。
- GPU-Driven 剔除 + `DrawIndexedIndirect`、`R-03` Task+Meshlet 管线与等价 CPU 剔除逐 Draw 路径渲染结果一致；Bindless 多材质 PBR 与动态 TLAS `RayQuery` 阴影/AO 产出准确像素响应。

### 7.2 契约与 CI 验收

| 编号 | 检查项 | 通过标准 |
| --- | --- | --- |
| T-01 | 原生类型与 `WaitIdle` 静态检查 | `ci_check.py` 在 `renderer/` 与 `rhi/core/` 下扫描 0 违规 |
| T-02 | 命令状态机与错误恢复测试 | 覆盖 `ReadyForBegin`/`Recording`/`InsideRenderPass`/`Executable`/`Submitted` 全部非法跳转 |
| T-03 | 多线程录制并发测试 | N 线程并行录制 + 主线程串行提交，TSan/ASan 零报警且输出确定 |
| T-04 | 池化复用与水位保护测试 | 未完成 `SubmissionToken` 前禁止复用命令列表与池化资源 |
| T-05 | 描述符缓存命中与多池轮转测试 | 稳态帧缓存命中率达标；故意触发单池耗尽后自动扩容且无泄漏 |
| T-06 | Render Graph 依赖推导与死通道测试 | DAG 拓扑序、死通道剔除、瞬态别名区间、AS WAW/跨队列同步与外部资源收尾状态全部校验通过 |
| T-07 | GPU-Driven Compute + Indirect / `R-03` Meshlet 测试 | Compute 写出间接参数缓冲后经屏障供 `DrawIndexedIndirect` / `DispatchMeshIndirect` 读取，渲染结果准确一致 |
| T-08 | 能力回退测试 | 关闭 `computeShader` / `indirectDraw` / `bindless` / `rayTracing` / `meshShader` 后自动走回退路径正常出图 |

### 7.3 性能验收

| 指标 | 定义 | 目标 |
| --- | --- | --- |
| 稳态帧命令池复用率 | 池复用次数 / 总获取次数 | 100%（无帧内临时新建命令缓冲） |
| 描述符缓存命中率 | 稳态帧命中缓存绑定数 / 总绑定数 | ≥ 95%（Vertex/Fragment 拆分生效） |
| 冗余屏障消除率 | 合并/折叠的无效状态转换数 | 无连续相同只读状态冗余屏障 |
| 帧图编译开销 | `RenderGraph::Compile` CPU 耗时 | 稳态拓扑不变时可缓存跳过，重编译 < 0.2ms |
| GPU-Driven CPU 录制开销 | 千级对象剔除+间接绘制 CPU 耗时 | 与场景对象数量基本无关（O(1) 级提交） |

### 7.4 测试矩阵

| 模块/特性 | Null 后端 | Vulkan (Lavapipe/真机) | D3D12 | Metal | 说明 |
| --- | --- | --- | --- | --- | --- |
| 分层隔离与 CI 扫描 | 必测 | 必测 | 必测 | 必测 | 编译器隔离 + 正则检查 |
| 命令缓冲状态机 | 必测 | 抽测 | 抽测 | 抽测 | Null 覆盖全负例 |
| 多线程并行录制 | 必测 | 必测 | 必测 | 抽测 | 验证线程安全与确定性 |
| 描述符缓存与拆分 | 必测 | 必测 | 必测 | 抽测 | 按阶段拆分与池轮转 |
| Render Graph 推导（含 AS 调度） | 必测 | 必测 | 必测 | 必测 | 依赖、别名、AS WAW 与跨队列同步 |
| GPU-Driven Indirect / `R-03` Meshlet | 必测（契约） | 必测 | 必测 | 抽测 | `Caps.indirectDraw` / `meshShader` 驱动与像素一致性 |
| Bindless PBR + 动态 TLAS `RayQuery` | 必测（契约） | 必测 | 必测 | 抽测 | 多材质动态索引、光追阴影衰减与验证层零报错 |

---

## 8. 里程碑

| 阶段 | 内容 | 退出条件 |
| --- | --- | --- |
| M1 | 确立三层架构边界、RHI 抽象核心与 CI 原生类型隔离门禁 | `MinimalRenderer` 零原生类型跑通；`T-01`/`T-02` 通过（**已达成**） |
| M2 | 落地每上下文独立命令管理器（`CommandContext`）与持久化命令池、多线程并行录制与 `Secondary` 抽象 | `T-03`/`T-04` 通过；稳态帧命令池复用率 100%（**已达成**） |
| M3 | 落地 `ResourcePool` 帧内回收、两阶段屏障批处理与 `DescriptorCache`（支持 Vertex/Fragment 阶段拆分） | `T-05` 通过；验证层零同步警告；描述符缓存命中率 ≥ 95%（**已达成**） |
| M4 | 在 `renderer/` 上层落地声明式 `RenderGraph`（DAG 编译、死通道裁剪、瞬态别名接入 `TransientResourcePool`） | `T-06` 通过；复杂多 Pass 管线零手写屏障正确运行（**已达成**） |
| M5 | 接入 GPU-Driven 剔除与 `DrawIndexedIndirect` 管线，并验证多后端能力回退路径 | `T-07`/`T-08` 通过；千级图元绘制 CPU 开销达标（**已达成**） |
| M6 | 高阶特性注入 `RenderGraph` 与 `SceneRenderer`（`AccelerationStructure` 调度、Bindless 多材质 GGX PBR、动态 TLAS `RayQuery` 阴影/AO、`R-03` `MeshletPass`） | `test_scene_renderer` 真实 Vulkan 验证层零报错通过阴影、多材质、Meshlet 像素一致性、稳态复用及受限 `Caps` 降级验证（**已达成**） |

里程碑依赖：M2 依赖 M1 的接口与状态机契约冻结；M3 的描述符缓存依赖 `BindingLayout` 与 `ShaderStageFlags` 拆分设计；M4 的 Render Graph 必须建立在 M3 屏障与 `RHI TransientResourcePool` 之上；M5 依赖 M4 的自动异步 Compute/Graphics 同步调度；M6 依赖 M4/M5 帧图与底层 Vulkan M8/M9 高阶能力对齐。

---

## 9. 风险与对策

| 风险 | 影响 | 对策 |
| --- | --- | --- |
| RHI 抽象过厚，过早掺入场景/材质概念 | 耦合爆炸，性能与可维护性同步恶化 | 严格恪守“薄”封装原则，高层逻辑保留在 `renderer/` |
| 描述符每帧全量重建引发 CPU 瓶颈 | Vulkan/DX12 下帧率受限于驱动调用 | 按更新频率和着色器阶段拆分 Set，叠加内容哈希缓存与 Bindless |
| 多线程录制顺序错乱或状态污染 | 画面随机闪烁或崩溃 | 每上下文独占 `CommandContext` + `Secondary` 继承隔离 + 主线程确定序提交 |
| 帧内屏障遗漏或冗余 | 验证层报错、画面花屏或 GPU 气泡 | Render Graph 推导 + 两阶段批处理 + UAV 写后写强屏障约束 |
| 命令缓冲/资源池提前回收 | GPU 读到已覆写内存导致设备丢失 | 强制绑定逐队列 `SubmissionToken` 水位，禁止按帧号猜测 |
| GPU-Driven 间接参数越界或同步缺失 | GPU Hang / `DeviceLost` | Compute 写后强插 `IndirectArgument` 屏障，开启 `maxDrawIndirectCount` 校验 |

---

## 10. 决策记录与遗留问题

### 10.1 架构与接口决策记录（Q-01～Q-10）

| 编号 | 问题 | 决策 | 落地 |
| --- | --- | --- | --- |
| Q-01 | RHI 是否应直接内置场景材质或帧图调度 | 否；RHI 保持直接对应 GPU 概念的“薄”封装，场景、材质与 Render Graph 位于 `renderer/` 层 | 已落地（`rhi/core/`、`renderer/`） |
| Q-02 | 多线程命令录制如何避免锁竞争 | 采用 Unreal 风格的每 RHI 上下文独立命令管理器与持久化命令缓冲池，配合主/次级命令缓冲 | 已落地（`rhi/core/command_context.h`） |
| Q-03 | Vulkan `VkDescriptorSet` 更新瓶颈如何治理 | 引入 `DescriptorCache` 缓存，并按更新频率及着色器阶段（Vertex/Fragment）拆分绑定集 | 已落地（`rhi/core/descriptor_cache.h`、`vk_pipeline.cpp`） |
| Q-04 | 次级命令缓冲在不支持原生 Bundle/Secondary 的后端如何落地 | 由 RHI 在 `Secondary` 内录制 IR，在 `ExecuteSecondary` 时展开到主命令缓冲 | 已落地（`null_command_list.cpp`、`vk_queue_cmd.cpp`） |
| Q-05 | Render Graph 如何与 RHI 瞬态资源协同 | Render Graph 在编译期完成依赖与寿命分析后，通过 `TransientResourcePool::DeclarePasses` 驱动底层内存别名 | 已落地（`renderer/graph/render_graph.h`） |
| Q-06 | 资源同步应该全部手动还是全部交给 Render Graph | 保留两级控制：日常由 Render Graph + RHI 自动模式推导屏障；专家路径允许关闭自动模式手写 `ResourceBarrier` | 已落地（`render_graph.cpp`、`vk_queue_cmd.cpp`） |
| Q-07 | GPU-Driven 间接绘制失败或硬件不支持时如何处理 | 上层根据 `Caps.computeShader && Caps.indirectDraw` 自动降级回 CPU 剔除 + 常规合批绘制 | 已落地（`renderer/passes/gpu_driven_culler.h`） |
| Q-08 | 同一状态（如连续 Compute `StorageWrite`）是否需要屏障 | 必须发射 Execution/Memory/UAV 屏障，禁止按状态相等折叠 | 已落地（`render_graph.cpp`） |
| Q-09 | 资源池化复用何时才算安全 | 必须严格等待关联所有队列的 `SubmissionToken` 完成，禁止按固定帧数盲猜 | 已落地（`rhi/core/resource_pool.h`） |
| Q-10 | 帧内是否允许同步阻塞 `WaitIdle` | 严禁帧内调用，仅允许在初始化、设备丢失重建或退出 `Shutdown` 阶段使用 | 已落地（`scripts/ci_check.py`） |

### 10.2 遗留问题

| 编号 | 问题 | 待定内容 | 前置条件 |
| --- | --- | --- | --- |
| R-01 | Render Graph 异步计算（Async Compute）细粒度重叠策略 | **已落地**：`RenderGraph::Compile` 引入跨队列同步深度分层与同队列内聚拓扑排序，并按真实 DAG 数据依赖精确注入 `waitBatchIndices` 与跨队列 `postBarriers`，使无依赖的 Graphics（如 `DepthPrepass`）与 Async Compute（如 `GpuFrustumCull`）零等待并行重叠 | 已在 `render_graph.cpp` 与 `test_scene_renderer.cpp` 验证 |
| R-02 | ExecuteIndirect / MultiDrawIndirectCount 的多后端统一增强 | 针对旧版驱动对 `CountBuffer` 的支持差异补齐兼容层 | D3D12 与 Vulkan 真机压测阶段评估 |
| R-03 | Mesh Shader 与 GPU-Driven 剔除一体化管线 | **已落地**：`renderer::passes::MeshletPass` 实现 Async Compute 粗粒度分片剔除产出 `DispatchMeshIndirect` + Task 32 线程细粒度包围球视锥剔除（`EmitMeshTasksEXT`）+ Mesh 簇化生成几何的两级 GPU-Driven 通道，并在 `Caps.meshShader && Caps.taskShader` 不支持时自动回退至传统顶点管线 | 已在 `meshlet_pass.cpp`、`scene_renderer.cpp` 与 `test_scene_renderer.cpp` 验证 |

---

## 附录 A 后端差异与映射要点

| 抽象概念 | DirectX 12 | Vulkan | Metal | 架构约束 |
| --- | --- | --- | --- | --- |
| 命令缓冲管理 | `ID3D12CommandAllocator`（每线程每帧）+ `GraphicsCommandList` | `VkCommandPool`（每线程每帧）+ `VkCommandBuffer`（Primary/Secondary） | `MTLCommandQueue` + `MTLCommandBuffer`（轻量编码器） | 上层统一通过 `CommandContext` 获取，录制期间线程独占 |
| 资源状态与屏障 | `D3D12_RESOURCE_BARRIER`（Transition / UAV / Aliasing） | `VkImageMemoryBarrier2` / `VkBufferMemoryBarrier2`（Sync2） | 驱动自动 Hazard Tracking + 显式 `MTLFence` / `memoryBarrier` | 上层统一使用 `ResourceState` 与 `RenderGraph` 推导 |
| 描述符管理 | `ID3D12DescriptorHeap`（Shader-Visible 环形堆 + CPU 缓存） | `VkDescriptorSet` + `VkDescriptorPool` 轮转 + 阶段拆分缓存 | `MTLArgumentBuffer` / 直接槽位绑定 | 上层通过不可变 `BindingSet` + 阶段拆分绑定；高频走 `BindlessHeap` |
| 瞬态资源与别名 | Placed Resource on `ID3D12Heap` + Aliasing Barrier | `VkDeviceMemory` 子偏移绑定 + 内存屏障 | `MTLHeap` + `makeAliasable` | 由 `RenderGraph` 计算区间，RHI `TransientResourcePool` 实现别名 |
| GPU 驱动渲染 | `ExecuteIndirect`（`CommandSignature`） | `vkCmdDrawIndexedIndirect` / `vkCmdDrawIndexedIndirectCount` / `vkCmdDrawMeshTasksIndirectEXT` | `MTLIndirectCommandBuffer`（ICB） | 依赖 `Caps.indirectDraw` / `Caps.meshShaderIndirect`，不支持时自动降级回退 |

---

## 附录 B 错误码与处理建议

| 错误码 | 典型触发场景 | 建议处理 |
| --- | --- | --- |
| `InvalidState` | 未 `Begin` 即录制、未 `EndRenderPass` 即 `End`、向未完成提交的 `CommandList` 调用 `Reset` | 检查 `CommandContext` 状态机与 `SubmissionToken` 完成状态 |
| `ValidationFailed` | `Secondary` 附件格式与主通道不匹配、Render Graph 外部资源状态闭合违约、混用自动/手动模式 | 开启 Debug 层定位违规 Pass 或调用点，修复录制顺序 |
| `Unsupported` | 在 `Caps` 不支持的设备上创建 GPU-Driven 管线或请求未启用能力 | 依据 `Caps` 切换至 CPU 剔除/Fragment 等回退路径 |
| `OutOfMemory` | 瞬态资源预算超限或池化显存耗尽 | 调整 Render Graph 分辨率/别名策略或调大池预算并触发 `TrimUnused` |
| `DeviceLost` | GPU 挂起、驱动重置（常见于错误的间接绘制参数或屏障缺失） | 停止提交，按 `RHI v1.1` 5.15 设备重建协议重置 `Device`、`CommandContext` 与资源池 |

---

## 附录 C 版本变更记录

| 版本 | 变更 |
| --- | --- |
| v0.1 | 原始笔记：梳理 RHI 分层、每上下文命令管理、资源屏障/池化/描述符缓存与 Render Graph / GPU-Driven 方向 |
| v1.0 | 按 `Rhi 设计文档.md` 规范化重构为完整 10 章架构设计文档，对齐 `RHI v1.1` 契约、两阶段命令模型、契约矩阵、验收标准、里程碑与跨后端映射表 |
| v1.1 | 完成 M1～M5 全量代码实现与验证：落地 `CommandList` 主/次级状态机、`CommandContext`、`DescriptorCache`（含 Vulkan 多池自动轮转）、`ResourcePool`、`renderer::graph::RenderGraph` 及 `renderer::gpu_driven::IndirectDrawDispatcher`，并通过 `test_graphics_architecture`（Null + Vulkan `llvmpipe`）验证 |
| v1.2 | 落地端到端多通道 `SceneRenderer`、`DebugHudPass`、`FpsCamera`、`RenderGraph::ImportSwapChainImage` 与 `R-01` Async Compute 细粒度重叠调度，升级 `window_app` 完整接入平台输入/IME/电源与场景渲染管线，并通过 `test_scene_renderer`（Null + Vulkan 1.3 逐字节像素一致性与稳态 100% 池复用）验证 |
| v1.3 | 补齐 `rhi/backends/vulkan/` M1～M9 全量高阶能力（`VulkanBindlessHeap` + `nullDescriptor`、BLAS/TLAS 构建/更新/压缩、`RayTracingPipeline` + SBT + `RayQuery`、Task/Mesh 着色器、SPIR-V 反射、后台异步 PSO 编译、自定义边界色、属性除数、MSAA 深度解析、管线统计与 `VK_LAYER_KHRONOS_validation` 桥接），通过 `test_vulkan_backend` 真实验证层零报错回归 |
| v1.4 | 将高阶渲染特性注入 `RenderGraph` 与 `SceneRenderer`：`RenderGraph` 扩展 `ImportExternalAccelerationStructure`（自动推导 AS 构建/更新 WAW、跨队列 `postBarriers` 与 `C-09` 收尾闭合）与 `SetBindlessHeap`；落地遗留项 `R-03`（`MeshletPass` 两级 GPU-Driven Task+Mesh 剔除与渲染管线）；`SceneRenderer` 集成 Bindless 多材质 GGX 微表面 PBR、静态 BLAS + 动态帧级更新 TLAS + `RayQueryShadowPass` 混合光追阴影/AO 及受限 `Caps` 自动优雅降级，并通过真实 Vulkan `VK_LAYER_KHRONOS_validation` 零报错端到端像素回归 |

---

## 附：文档维护约定

- 任何涉及 `CommandContext`、Render Graph 与 RHI 边界的语义调整，必须同步更新第 4 章伪代码、第 6 章契约矩阵与 [Rhi 设计文档.md](file:///home/antigravity/upload/Rhi%20%E8%AE%BE%E8%AE%A1%E6%96%87%E6%A1%A3.md)。
- 新增后端特化或性能优化快路径时，必须同时给出对应的回退路径与 `Stats` 可观测指标。
- 每次版本升级在附录 C 记录变更，已冻结的强制契约未经架构评审不得放宽。
