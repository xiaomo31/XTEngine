# RHI 设计文档

版本：v1.5（独立 `Caps.rayQuery` 与加速结构解耦 + 多适配器稳定性 + Vulkan 1.4 真机/Lavapipe 双端实测对齐）
状态：接口冻结，已通过 Null 与真实 Vulkan 后端（Adreno 840 Turnip + Mesa Lavapipe + `VK_LAYER_KHRONOS_validation`）M1～M9 及 v1.4/v1.5 扩展全量验证
适用范围：渲染器与图形后端（Vulkan / D3D12 / Metal / 其他）之间的抽象层
核心约束：渲染器仅依赖 RHI 契约；RHI 集中管控后端差异；允许受控泄漏，不允许原生类型随意渗透。

> 版本说明：v1.2 在保持 v1.0/v1.1 全部公共接口与核心契约（C-01～C-55、T-01～T-40）完全兼容的基础上，补齐了 `engine/rhi/backends/vulkan/` 的全部 M8/M9 与高阶扩展落地（`VulkanBindlessHeap` + `VK_EXT_robustness2` `nullDescriptor`、`VK_KHR_acceleration_structure` 构建/更新/压缩、`VK_KHR_ray_tracing_pipeline` + SBT + `VK_KHR_ray_query`、`VK_EXT_mesh_shader`、SPIR-V 二进制反射、真异步 PSO 编译、自定义边界色、顶点属性除数、MSAA 深度解析、多计数器管线统计与 Khronos 验证层集成）。v1.3 将 `engine/rhi/core` 的主/次级命令列表、`CommandContext`、`DescriptorCache`、`ResourcePool` 与跨 API 屏障映射的规范正文统一收口到本文（5.3、5.19、4.2）。v1.4 新增 `Caps.multiDrawIndirectCount`、`CommandList::DrawIndexedIndirectCount`（闭合 `RA-R-02`）与 `ReadbackDesc` 异步 Buffer-to-Buffer 回读。v1.5 将 `Caps.rayQuery` 与 `AccelerationStructure` 从 `Caps.rayTracing`（`VK_KHR_ray_tracing_pipeline` / SBT / `DispatchRays`）解耦（Q-165），使仅具备硬件 AS + `VK_KHR_ray_query` 的移动 GPU（如 Adreno 840 / Turnip）可直接启用硬件 RayQuery。历史演进与逐项决策见第 10 章与附录 C。
> 阅读方式：第 2、3 章定义边界与不变量；第 4 章为关键机制实现约束；第 5 章为接口契约与数据结构；第 6、7 章是评审与验收依据。伪代码不约束具体编码风格，但其中的语义、校验顺序与错误码具备约束力。
> 文档体系：总览与边界规则见 [docs/README.md](./README.md)。本文（编号前缀 `RHI-`）是 `engine/rhi/core` + `engine/rhi/backends` 的唯一权威规范；其上层的 Render Graph、GPU-Driven 与 `SceneRenderer` 见 [渲染架构设计文档.md](./渲染架构设计文档.md)（`RA-`），平台窗口/输入/显示见 [平台与窗口设计文档.md](./平台与窗口设计文档.md)（`WIN-`）。跨文档编号引用规则见文末“文档维护约定”。

## 目录

1. 概述
2. 架构分层
3. 核心抽象
4. 关键机制设计
5. 接口设计草案（C++ 风格伪代码）
6. 接口契约矩阵
7. 验收标准
8. 里程碑
9. 风险与对策
10. 决策记录与遗留问题
附录 A 后端差异与映射要点
附录 B 错误码与处理建议
附录 C 版本变更记录
附录 D 压缩与深度格式
附：文档维护约定

---

## 1. 概述

RHI 是渲染器与具体图形 API 之间的唯一屏障。渲染器通过 RHI 创建资源、录制命令、提交队列，不直接持有 VkImage、ID3D12Resource 等原生对象。RHI 的目标不是制造绝对真空的抽象，而是将后端差异集中管控在可控边界内。

### 1.1 设计目标

- 单一依赖方向：渲染器 → RHI → 后端。禁止 RHI 反向依赖渲染器。
- 后端透明：通用渲染逻辑中不出现具体图形 API 类型。
- 显式生命周期：GPU 资源销毁必须与 GPU 执行完成同步，不依赖析构函数。
- 批处理与异步：资源创建、数据上传、命令提交支持批处理和延迟执行。
- 自动优先，手动可关：默认自动管理资源状态与屏障；专家可关闭自动机制并手动控制。
- 能力查询与受控特化：后端差异通过 Caps 查询暴露；必要时提供可替换的特化路径。
- 多线程友好：支持多线程并行录制命令列表，提交串行化由队列管理。
- 契约可测试：核心不变量（句柄代际、销毁水位、屏障模式、上传可见性）必须可由 Null 后端与 CI 规则自动验证。
- 可诊断：任何拒绝或失败都返回稳定错误码并携带上下文，避免"静默错误"。
- 可观测：提供 GPU 查询（时间戳/遮挡/管线统计）与 CPU 侧统计快照，性能问题可定位、可回归。
- 可恢复：设备丢失可检测，重建流程显式化，不依赖静默重试。
- 可渐进落地：Null 后端先行，接口按里程碑扩展，避免一次性大爆炸式设计。

### 1.2 非目标

- 不追求完全抹平所有后端差异。
- 不替代渲染器的高层场景管理、材质系统、剔除逻辑。
- 不强制所有后端支持完全相同的特性集。
- 不保证零开销抽象；性能关键路径允许受控快路径。
- 不提供跨后端的着色器语言或编译抽象（由上层着色器编译器/材质系统负责）。RHI 只通过 `Caps.shaderLanguage` 声明当前后端期望的字节码格式（SPIR-V / DXIL / MSL），渲染器负责提供对应字节码；RHI 不做跨语言转换。
- 不承担窗口系统、输入事件与显示模式管理，仅消费原生窗口句柄并输出画面。
- v1.0 覆盖光追与网格着色（见 5.16～5.18），但不覆盖可变速率着色（VRS）、着色器执行重排（SER）等更细粒度扩展；这些由后端特化或后续版本决定。
- 不覆盖几何/曲面细分着色：v1.0 不提供 Geometry/Tessellation 阶段；如后续需要，再引入对应 `ShaderStage` 与 `PipelineDesc` 字段，并补齐契约与测试。
- 不承担场景级加速结构内容维护：BLAS/TLAS 的几何、实例与变换由渲染器构建，RHI 只负责创建、构建/更新、压缩与绑定。
- 不提供自动设备热切换；设备丢失由渲染器按显式重建协议处理。
- 不承担帧图（Frame Graph）调度与跨队列自动负载均衡；`TransientResourcePool` 只消费渲染器给出的寿命区间，不负责区间划分或依赖推导。

### 1.3 术语与约定

| 术语 | 含义 |
| --- | --- |
| 句柄（Handle） | 值语义的槽位索引 + 代际 + 设备标识，可平凡复制，不表示所有权 |
| 槽位（Slot） | Device 内部对象池中的一项；一个槽位在生命周期内可被不同代对象复用 |
| 代际（Generation） | 槽位每次失效/复用时递增的计数，用于识别过期句柄 |
| 水位（Watermark） | 某一条队列时间线上已提交/已完成的值；延迟销毁按**队列逐个**比较，不跨队列比较数值 |
| 录制期 | 向 CommandList 记录命令的阶段，只维护局部状态并产出后端无关的中间表示（IR） |
| 提交期 | Queue::Submit 内部阶段，解析 IR 中的资源用途、插入屏障并 finalize 为后端原生指令 |
| 自动模式 | `automaticBarriers == Enabled`（或 `Inherit` 且 Device 默认开启），RHI 负责资源状态转换与屏障 |
| 手动模式 | `automaticBarriers == Disabled`，屏障完全由调用者负责 |
| 受控泄漏 | 通过白名单接口与目录隔离暴露原生对象，而非在通用代码中开放原生类型 |
| 适配器（Adapter） | 后端枚举出的物理/逻辑设备描述；用于选择并创建 `Device`，本身不可创建资源 |
| 帧槽（Frame Slot） | 帧内资源集合的索引（`frameIndex % framesInFlight`），决定本帧独占的 CommandList、绑定集与暂存区 |
| 加速结构（AS） | BLAS 存几何、TLAS 存实例引用；构建（Build）完成后才可用于光追查询 |
| 着色器绑定表（SBT） | 光追管线各组（raygen/miss/hit/callable）的记录数组，由 RHI 计算布局 |
| 着色器组（Shader Group） | 光追管线中的一个组：一个 RayGen/Miss/Callable，或 ClosestHit(+AnyHit/Intersection) 组成的 Hit 组 |

统一约定：

1. 所有长度、偏移、尺寸单位为字节（纹素维度除外，按元素计）。
2. 所有时间参数单位为纳秒（`timeoutNs`），`UINT64_MAX` 表示无限等待；但 `CreatePipeline` 内部等待必须设定有限上限，`WaitPipelineReady` 与 `GetQueryResults` 禁止传入 `UINT64_MAX`（传入返回 `InvalidArgument`）。
3. 所有 `Desc` 结构零初始化后使用，未显式赋值的字段取其声明的默认值。
4. `debugName` 由调用者保证在对象存活期内有效（推荐字符串字面量）；RHI 不拷贝。
5. 所有资源创建接口返回 `Result` 且标注 `[[nodiscard]]`，禁止忽略返回值。
6. 所有指针参数（`Queue*`、`Fence*`、`CommandList*`、`SwapChain*`、`UploadManager*`、`ReadbackManager*`、`DebugLayer*`、`BindlessHeap*`、`TransientResourcePool*`、`RayTracingPipeline*`、`ShaderBindingTable*`、`AccelerationStructure*`）生命周期由 Device 拥有，调用者不得 `delete`。
7. 坐标约定：视口原点左上、窗口坐标 Y 向下，NDC 深度 `[0,1]`；由后端适配层完成与原生约定的转换（如 NDC Y 方向、Vulkan 的 `VK_KHR_maintenance1` 负高度视口）。深度范围 `[0,1]` 在 Vulkan/D3D12/Metal 上一致，无需额外转换。
8. 线程安全在 4.10 明确标注；未标注的接口默认不可并发调用同一对象。
9. 命名约定：`XxxStage` 为单值枚举，`XxxStageFlags` 为位掩码；禁止把单值枚举当位掩码使用（见 5.1 的 `ShaderStage` / `ShaderStageFlags`）。
10. 所有时间线值（`FenceValue`）只在其所属 Fence/队列内可比；跨队列只允许"等待 token"，不允许比较大小。
11. 容量哨兵统一：`Caps` 中容量字段用 `kUnlimited` 表示"无额外限制"，`0` 表示"不支持或后端未填充"；禁止再用 `0` 表示无限制（见 5.1）。
12. `SubmissionToken` 为值语义（`deviceId + queueId + value`），不持有任何裸指针；跨帧引用只允许使用 token，完成性查询经 `Device::IsTokenComplete`。
13. `TextureSubresourceRange` 中 `mipCount == 0` 表示"直至最后一个 mip"，`arrayLayerCount == 0` 表示"直至最后一层"；要求单子资源的接口必须显式传 1。

### 1.4 设计原则与权衡

| 原则 | 具体做法 | 代价 / 权衡 |
| --- | --- | --- |
| 显式优于隐式 | 销毁、屏障、可见性都由显式接口驱动 | 调用方代码量增加；必须靠文档与 Debug 校验兜底 |
| 默认安全，专家可关 | 自动屏障、延迟销毁默认开启 | 自动模式可能保守，需性能基准监控 |
| 失败可诊断 | 稳定 `ErrorCode` + Debug 层上下文 | 错误路径分配与字符串格式化成本，仅在错误路径发生 |
| 不隐藏同步 | `WaitIdle` 只用于初始化/退出；帧内用 Fence | 需要渲染器维护帧节奏与帧内资源池 |
| 受控泄漏 | 白名单接口 + 目录隔离 + CI 检查 | 必须有平台适配层作为唯一出口 |
| 可验证 | Null 后端 + 契约测试 + CI 规则 | 初期投入较大，但避免后端接入时返工 |

---

## 2. 架构分层

```mermaid
flowchart TD
    Renderer["Renderer<br/>场景 / 材质 / 剔除 / 渲染图 / 后处理"]
    RHI["RHI<br/>Adapter / Device / Resource / CommandList / Pipeline / BindingSet<br/>Queue / Upload / Readback / Query / Stats / Caps / Debug"]
    Backends["Vulkan / D3D12 / Metal / Null"]

    Renderer -->|"仅依赖 RHI 契约"| RHI
    RHI -->|"后端实现"| Backends
```

### 2.1 模块划分

| 模块 | 内容 | 允许依赖 |
| --- | --- | --- |
| `engine/rhi/core` | 句柄、`Result`、描述结构、状态枚举、契约校验以及 Device/资源抽象接口声明；后端无关工具层 `CommandContext` / `DescriptorCache` / `ResourcePool`（5.19） | 标准库 |
| `engine/rhi/backends/vulkan` | Vulkan 实现（含 `VulkanSwapChain`） | `engine/rhi/core`、Vulkan SDK |
| `engine/rhi/backends/d3d12` | D3D12 实现（含 DXGI SwapChain） | `engine/rhi/core`、D3D12 SDK |
| `engine/rhi/backends/metal` | Metal 实现（含 `CAMetalLayer` SwapChain） | `engine/rhi/core`、Metal SDK |
| `engine/rhi/backends/null` | 契约验证用空后端（含 `NullSwapChain`） | `engine/rhi/core` |
| `engine/rhi/platform` | WSI 表面桥接与原生窗口宿主（GLFW/SDL2/Headless）（除工具层外唯一允许原生类型的目录） | `engine/rhi/core` + 平台 SDK |
| `engine/rhi/tools` | 调试/分析工具（受控泄漏白名单） | `engine/rhi/core`、`engine/rhi/platform` |
| `renderer` | 通用渲染逻辑（Render Graph / GPU-Driven / `SceneRenderer`，详见 [渲染架构设计文档.md](./渲染架构设计文档.md)） | `engine/rhi/core` |

> 目录组织约定（v1.1，Q-156）：推荐采用按模块就近放置（头文件 `.h` 与源文件 `.cpp` 同目录共存，如 `engine/rhi/core/`、`engine/rhi/platform/`、`engine/rhi/backends/vulkan/`），以仓库根为统一包含路径（`-I.`），避免 `include/` 与 `src/` 物理割裂，同时由 CI 静态扫描继续严格守卫模块边界。

### 2.2 禁止事项

- 渲染器头文件中不得包含后端原生头文件。
- RHI 通用接口不得返回原生对象指针，除非通过显式 `GetNativeHandle()` 受控接口。
- 后端实现不得回调渲染器逻辑。
- `engine/rhi/core` 不得包含任何后端 SDK 头文件。
- 渲染器不得持有 `Queue*`、`Fence*` 等 Raw 指针跨帧保存；需要持久引用时使用句柄或由 Device 查询。

### 2.3 受控泄漏的四种形式

| 形式 | 用途 | 约束 |
| --- | --- | --- |
| `GetNativeHandle(NativeTypeTag)` | 调试工具、性能分析器、平台集成 | 仅 `engine/rhi/platform` 与工具层调用；CI 禁止出现在 renderer |
| `NativeTypeTag` 枚举 | 明确可暴露的原生对象种类 | 新增种类需评审，禁止 `void*` 泛化滥用 |
| 互操作导入接口（`Device::WrapNativeTexture`，见 5.2/5.11） | 与外部引擎/视频解码共享纹理 | 仅平台适配层；导入对象的所有权与同步需显式声明 |
| 后端专属扩展接口（`Device::QueryExtension(name, version, out)`，见 5.2/5.11） | 某后端独有能力 | 必须有非原生回退路径，否则只能通过 Caps 关闭 |

CI 规则：对 `engine/renderer/` 与 `engine/rhi/core` 做正则扫描，命中 `Vk`、`ID3D12`、`MTL`、`#include <vulkan` 等原生模式即失败，且除 `engine/rhi/core/device.h` 声明受控泄漏虚接口外禁止出现 `GetNativeHandle`、`QueryExtension`、`WrapNativeTexture`；`engine/rhi/platform` 与 `engine/rhi/tools` 使用白名单放行，且白名单文件需评审签字。

---

## 3. 核心抽象

### 3.1 对象总览

| 对象 | 职责 | 关键约束 |
| --- | --- | --- |
| Adapter | 物理设备描述与能力预览（名称、类型、显存、Caps） | 只读快照；不可创建资源；不保证跨进程索引稳定 |
| Device | 资源创建工厂、能力查询、队列获取 | 根对象，线程安全创建；由 `CreateDevice` 创建、`Shutdown` 销毁 |
| Buffer | 顶点/索引/常量/结构化缓冲 | 句柄持有，显式销毁 |
| BufferView | 缓冲区的类型化视图（结构化/纹素缓冲） | 不可变，随 Buffer 失效 |
| Texture | 纹理资源（含 mip/array/sample） | 元数据由 RHI 提供 |
| TextureView | 纹理的子资源视图（mip/array/format 重解释） | 不可变，随 Texture 失效 |
| Sampler | 采样状态 | 不可变 |
| Shader | 着色器模块 | 支持反射信息 |
| PipelineLayout | 管线资源布局（绑定布局 + push constant 范围） | 创建成本中，鼓励复用 |
| BindingLayout | 绑定布局 | 不可变，早期校验 |
| Pipeline | 预烘焙管线状态 | 创建成本高，鼓励复用 |
| BindingSet | 不可变资源绑定集 | 按布局分组，早期校验 |
| CommandList | 命令录制容器 | 支持多线程并行录制 |
| Queue | 命令提交与同步 | 提交串行化 |
| Fence | GPU/CPU 同步（时间线） | 驱动延迟销毁 |
| SwapChain | 交换链抽象 | 平台相关，受控特化 |
| UploadManager | CPU→GPU 数据批处理上传 | 延迟执行，提交前插入 |
| ReadbackManager | GPU→CPU 回读与映射 | 必须等待对应提交 token |
| QueryPool | GPU 查询（时间戳/遮挡/管线统计） | 结果需对应提交完成后读取 |
| Stats | 运行时统计快照（内存、管线、上传、屏障、绘制数） | 只读、非阻塞、可清零 |
| BindlessHeap | 描述符索引池（采样纹理/存储纹理/采样器/缓冲） | 槽位代际 + Free 水位；更新时序受 Caps 约束 |
| TransientResourcePool | 帧内瞬态资源的别名池 | 句柄由池拥有，帧末失效；仅允许 GpuOnly |
| AccelerationStructure | BLAS/TLAS 加速结构（光追与 GPU 剔除） | 构建完成后才可被引用；延迟销毁按 token 水位 |
| ShaderBindingTable | 光追着色器绑定表（raygen/miss/hit/callable 记录） | 布局与对齐由 RHI 校验；内部持有记录缓冲 |
| RayTracingPipeline | 光追管线（着色器组 + 递归/负载上限） | 独立光追管线对象，经 `Destroy` 延迟回收 |
| Caps | 后端能力查询 | 渲染器据此选择路径 |
| DebugLayer | 命名、标记、验证与诊断输出 | 可在 Release 降级为 no-op |
| CommandContext | 每线程/每帧槽独占的持久化命令缓冲池与水位追踪（5.19） | 后端无关 `engine/rhi/core` 工具层；线程独占不加锁 |
| DescriptorCache | 基于 64 位内容哈希（含代际）的 `BindingSet` 缓存与阶段拆分（5.19） | 后端无关 `engine/rhi/core` 工具层；Vulkan 单池耗尽自动轮转 |
| ResourcePool | 按描述签名与逐队列 `SubmissionToken` 水位复用的跨帧资源池（5.19） | 后端无关 `engine/rhi/core` 工具层；不做内存别名 |

光追与网格着色的对象遵循同一套句柄、销毁与线程安全模型：`AccelerationStructure`、`ShaderBindingTable`、`RayTracingPipeline` 均由 Device 创建、经 `Destroy` 延迟回收；网格着色复用 `Pipeline`（`ShaderStage::Mesh/Task`），不引入第四种管线对象。

### 3.2 句柄设计

```cpp
namespace rhi {

using DeviceId = uint32_t;

template<typename T>
struct Handle {
    uint32_t index = 0;       // 0 表示无效
    uint32_t generation = 0;  // 槽位代际
    DeviceId deviceId = 0;    // 0 表示未绑定设备；由创建接口填写

    bool IsValid() const { return index != 0; }

    friend bool operator==(Handle a, Handle b) {
        return a.index == b.index && a.generation == b.generation &&
               a.deviceId == b.deviceId;
    }
    friend bool operator!=(Handle a, Handle b) { return !(a == b); }
};

}
```

规则：

1. Device 内部维护槽位池；`index` 从 1 开始分配，槽位记录所属 `DeviceId`。
2. 资源销毁时 `generation++`，旧句柄立即失效。
3. 槽位复用后再次 `generation++`，防止 ABA（即一个完整生命周期至少递增两次）。
4. `Destroy` 对无效句柄返回 `ErrorCode::InvalidHandle`；对过期代际返回 `ErrorCode::StaleHandle`；对受管/外部拥有的槽位（瞬态池资源、SwapChain 拥有的图像/视图及 SBT 内部记录缓冲，见 3.3、5.9、5.17、4.17）返回 `ErrorCode::ValidationFailed`；任何情况下不得崩溃。
5. 跨 Device 使用返回 `ErrorCode::ForeignHandle`：先排除 `index == 0`（`InvalidHandle`），再比较 `Handle::deviceId`，最后由目标 Device 的槽位表复核（含越界检查），避免仅靠代际碰撞误判。
6. 句柄可平凡复制，不作为所有权凭证；所有权由 Device 的销毁协议管理。
7. 以句柄为键时必须使用 `(deviceId, index, generation)` 组合，禁止仅用 `index`。
8. 平台适配层对象的句柄来源必须显式：SwapChain 由平台层创建，句柄通过 `SwapChain::GetHandle()` 取得，用于 `Device::GetSwapChain`、`Device::Destroy` 与调试；禁止自行构造句柄。
9. 句柄在 Device `Shutdown` 后全部失效；`Shutdown` 之后除 `Shutdown` 本身（幂等，重复调用返回 `Ok`）外，返回 `Result` 的 Device 接口一律返回 `InvalidState`（设备状态检查优先于句柄校验），返回指针或值快照的接口返回 `nullptr` 或默认值（`IsLost`、`GetLastError`、`GetId`、`GetCaps`、`GetAdapterInfo` 为只读例外，`IsTokenComplete` 按 5.2 返回 `false`），Release 下其它行为未定义。
10. `DeviceId` 在进程内单调分配、永不复用；`Shutdown` 后仍保留，保证旧句柄交给已关闭的 Device 时按状态检查优先返回 `InvalidState`，交给其他/新建 Device 时因 `DeviceId` 不同返回 `ForeignHandle`，不会被新建 Device 误判为自身句柄。

### 3.3 所有权与生命周期约定

- Device 是所有 RHI 对象（含 SwapChain）的所有者，单个对象的 `Destroy` 是唯一释放入口（Device 级 `Shutdown` 统一释放全部对象）；SwapChain 由各后端通过 `Device::CreateSwapChain` 创建（平台层仅提供原生表面句柄 `nativeSurface`），句柄由 `SwapChain::GetHandle()` 取得，销毁统一经 `Device::Destroy`（见 5.2、5.9）。
- Device 自身由 `CreateDevice` 创建；`Device::Shutdown()` 只释放内部资源并把对象置为不可用状态，不析构自身。**C++ 对象的生命周期由持有 `std::unique_ptr<Device>` 的一方管理**，`Shutdown()` 成功后再 reset 指针，二者不可混淆。析构函数不得隐式等待 GPU，退出前必须显式 `WaitIdle()` 再 `Shutdown()`（见 5.2、4.9、4.15）。
- Adapter 为只读快照值对象，不参与销毁协议；`CreateDevice` 之后 `AdapterInfo` 的 `capsPreview` 不保证与 `Device::GetCaps()` 完全一致，运行时以 `GetCaps()` 为准。
- 视图对象（BufferView/TextureView）由 Device 创建，但生命周期不得超过其源资源；源资源销毁时其全部视图自动失效。
- BindingSet 持有其引用资源的弱引用语义：创建时不阻止资源销毁，但 Debug 层会记录引用并在资源销毁时告警（Release 下行为未定义，视为使用错误）。
- Pipeline 与 RayTracingPipeline 均持有 PipelineLayout、Shader、BindingLayout 的引用，且 ShaderBindingTable 持有其所属 RayTracingPipeline 的引用；上述被引用对象在仍有存活管线或 SBT 引用时销毁属使用错误，Debug 层报 `ValidationFailed`。
- CommandList 不持有资源的强引用；资源在录制中被引用后立即销毁属于使用错误，开发期由引用跟踪告警。
- 1.3 约定 6 列出的全部 Device 拥有对象（`Queue*`、`Fence*`、`CommandList*`、`SwapChain*`、`UploadManager*`、`ReadbackManager*`、`DebugLayer*`、`BindlessHeap*`、`TransientResourcePool*`、`RayTracingPipeline*`、`ShaderBindingTable*`、`AccelerationStructure*`）的生命周期与 Device 相同，渲染器不得释放；其所对应的句柄销毁后指针立即失效。
- **例外：`TransientResourcePool` 分配的 Buffer/Texture 句柄所有权归池**。调用者不得对其调用 `Device::Destroy`（返回 `ValidationFailed`）；`EndFrame` 后句柄代际递增并立即失效，内存待帧 token 完成后由池回收（见 5.15、4.17）。
- `BindlessHeap` 拥有其槽位，但不拥有槽位引用的 TextureView/Sampler/Buffer；被引用对象销毁后槽位内容视为未定义（见 5.14）。
- `AccelerationStructure`/`ShaderBindingTable`/`RayTracingPipeline` 由 Device 拥有并经 `Destroy` 延迟回收；SBT 的记录缓冲随 SBT 一起回收，AS 的设备地址在真正回收前保持有效（见 5.16～5.18、4.18）。

### 3.4 描述结构约定

- 所有 `*Desc` 以 `= default` 提供零值/合理默认，避免未初始化字段。
- 需要"未设置"语义的句柄字段默认 `{}`（index=0），由创建接口校验必需字段。
- 同一 `Desc` 内容相同即视为可复用（用于 Pipeline 缓存键），因此 `Desc` 必须可逐字段比较；禁止包含裸指针作为语义字段（`debugName` 除外，且不参与缓存键）。
- `Desc` 中的 `std::span` 只在调用期间有效；RHI 必须在返回前完成拷贝或消费，不得保存 span。

---

## 4. 关键机制设计

### 4.1 资源生命周期与延迟销毁

每个槽位维护状态机：`Free → Alive → PendingDelete → Free`。销毁不是释放，而是"登记回收水位"。

```cpp
enum class SlotState : uint8_t { Free, Alive, PendingDelete };

// 每个队列各自记录销毁时刻的已提交值；不同队列的时间线不可比较
// 定长数组，避免 Destroy 热路径分配
constexpr uint32_t kMaxQueues = 4;
struct QueueWatermark {
    Queue* queue = nullptr;
    FenceValue value = 0;
};

Result Device::Destroy(Handle<T> h) {
    if (isShutdown_)                              return Result::Failure(ErrorCode::InvalidState);
    if (h.index == 0)                             return Result::Failure(ErrorCode::InvalidHandle);
    if (h.deviceId != id)                         return Result::Failure(ErrorCode::ForeignHandle);
    if (h.index >= slots.size())                  return Result::Failure(ErrorCode::InvalidHandle);
    Slot& s = slots[h.index];
    if (s.state == SlotState::Free && s.generation == 0)
                                                  return Result::Failure(ErrorCode::InvalidHandle); // 槽位从未分配
    if (s.deviceId != id)                         return Result::Failure(ErrorCode::ForeignHandle);
    if (s.generation != h.generation)             return Result::Failure(ErrorCode::StaleHandle);
    if (s.state != SlotState::Alive)              return Result::Failure(ErrorCode::StaleHandle);
    if (s.poolOwned || s.swapChainOwned || s.sbtOwned) return Result::Failure(ErrorCode::ValidationFailed);

    s.state = SlotState::PendingDelete;
    s.generation++;                               // 旧句柄立即失效
    s.watermarkCount = 0;
    for (Queue* q : queues_) {                    // 保守策略：记录全部队列
        s.watermarks[s.watermarkCount++] = {q, q->GetLastSubmittedValue()};
    }
    pendingDelete.push_back(h.index);
    return Result::Success();
}

// 逐队列比较：只有每个队列 own completed 都追上 own target 才可回收
bool Device::IsReclaimable(const Slot& s) const {
    for (uint32_t i = 0; i < s.watermarkCount; ++i) {
        const QueueWatermark& wm = s.watermarks[i];
        if (wm.queue->GetCompletedValue() < wm.value) return false;
    }
    return true;
}

void Device::CollectGarbage() {
    for (uint32_t idx : pendingDelete) {
        if (!IsReclaimable(slots[idx])) continue;  // 仍有 GPU 工作引用该资源
        DestroyNativeObject(idx);                  // 此时才真正释放
        FreeSlot(idx);                             // 槽位可复用；复用时代际再次 +1
    }
    pendingDelete.remove_if(...);
}
```

要点：

1. 目标水位必须**按队列分别保存**：`target[q] = q.GetLastSubmittedValue()`。默认采用保守的“全部队列”策略，宁可稍晚回收也不提前释放；若实现能可靠判定资源从未被提交引用，可按要点 2 直接回收；后续可按资源的实际使用队列集合收缩。
2. 从未提交使用的资源：若实现能判定“无任何提交引用”，可在下一次 `CollectGarbage()` 直接回收；若采用保守策略记录各队列 `lastSubmittedValue`，则仍需等待这些提交完成，不得假设可立即回收。
3. 回收条件必须对每个相关队列成立（`∀q: q.GetCompletedValue() >= target[q]`）。**禁止**写成 `min(completed) >= max(lastSubmitted)`：不同队列的 `FenceValue` 相互独立，跨队列取 min/max 没有语义，会提前释放尚在执行的工作。
4. 视图（BufferView/TextureView）不单独等待：源资源 `Destroy` 时其视图句柄立即失效（代际递增），底层视图对象随源资源一并回收。
5. `Fence` 仅为队列内部时间线，随 `Device::Shutdown()` 统一释放（无独立 `CreateFence`/`Destroy(Handle<Fence>)`）；`Shutdown` 或设备丢失后全部既有 token 立即失效（此后 `Device::IsTokenComplete` 返回 false）。渲染器路径不得跨帧保留 `Fence*`，也不得用裸 `Fence*` 表达完成性；后端/诊断仅在对象存活期内临时借用 `GetTimelineFence`。
6. SwapChain 的图像由 SwapChain 自己持有，`Resize` 内部须先同步等待该 SwapChain 所有在飞呈现完成，再立即释放旧原生图像并使旧句柄失效（以满足 D3D12 `IDXGISwapChain::ResizeBuffers` 等后端前置约束，见 5.9），不走帧后异步延迟回收。
7. `CollectGarbage()` 内部串行化，可在任意线程调用；禁止在 `Destroy` 内部同步等待 GPU。
8. 进程退出时允许先 `Device::WaitIdle()` 再 `Shutdown()` 强制释放；这是唯一允许绕开水位的路径，且不得在帧循环中出现。

### 4.2 资源状态与屏障（两阶段模型）

自动屏障分为两个阶段。**录制/提交边界：`CommandList::End()` 只完成录制期校验并产出与后端无关的中间表示（IR），不产出可直接提交的原生命令缓冲；`Queue::Submit` 是唯一把 IR 解析、插入屏障并 finalize 为后端原生指令的位置。** 因此录制期写入的任何 CPU 数据（push constant、动态状态、调试标签等）都必须由 IR 拷贝持有，不得依赖调用者缓冲区在提交时仍然有效。

1. **录制期**：CommandList 记录资源用途、绑定与绘制信息到 IR，更新本 CommandList 局部状态；不直接修改全局资源状态。
2. **提交期**：`Queue::Submit` 按提交顺序获取 Device 全局资源状态表，解析每个 CommandList 的 IR，发射必要屏障并完成 finalize。

**录制期记录结构（概念）：**

```cpp
struct UsageEvent {
    uint32_t resourceSlot;
    TextureSubresourceRange range; // 仅纹理有效，默认 0 表示整资源
    ResourceState requiredState;
    bool isWrite;
    uint32_t commandOrdinal;   // 命令序号，用于定位屏障插入点
};
```

- 录制期只做三件事：记录用途、做本 CommandList 内的局部冲突检测、记录手动屏障位置。
- 录制期不做跨 CommandList 的可见性推断，因为提交顺序此时未确定。
- 局部冲突（同一资源在 Draw 与 Dispatch 之间状态不兼容）可提前告警，但真正的屏障在提交期发射。

**提交期处理：**

1. 锁定全局状态表的相关分片（按资源槽位分片，避免单锁）。
2. 按 `SubmitDesc.commandLists` 顺序逐条处理；批内顺序即执行顺序。
3. 对每个 `UsageEvent`，比较全局当前状态与 `requiredState`：
   - 不同 → 在多条命令之间插入转换屏障，并更新全局状态；
   - 相同且前后都不是写 → 不发射屏障；
   - 相同状态且前后至少一次为写（除同一 RenderPass 内固定功能附件的连续写外）→ **必须发射对应的执行/内存/UAV 屏障**；不仅覆盖**存储写**（`StorageWrite`、`StorageReadWrite`、加速结构写、UAV），同样覆盖同状态连续拷贝/清零写（`CopyDst → CopyDst`）、连续显式解析写（`ResolveDst → ResolveDst`）及跨 Pass 清屏与附件读写（如 Pass 外 `ClearRenderTarget`/`ClearDepthStencil` 紧跟 `BeginRenderPass`）；状态相等不能作为省略屏障的依据。
   - 固定功能附件（`RenderTarget`、`DepthWrite`、`DepthReadWrite`）在同一 RenderPass 内对同一子资源的连续写由绘制顺序保证，**不得插入屏障**（Vulkan 在 render pass 内插屏障属非法）；跨 RenderPass 或 Pass 外清屏与 Pass 之间的写-写/写-读仍按上条发射屏障。
   - 该资源在本批内首次使用时，`before` 取全局状态（可能来自上一帧）。
4. 记录最后一次写入者与目标状态，供下一批次使用。
5. 完成后释放分片锁；屏障已内联进最终命令缓冲。
6. 提交期校验失败（自动/手动混用、非法状态、缺失依赖）必须在写入全局状态表**之前**完成；无法预先完成时，必须回滚本批已写入的状态，禁止留下半更新的全局表。

**规则：**

- 自动屏障只保证同一队列内、按提交顺序的依赖。
- 全局状态表对 Buffer/AS 按 `(资源槽位, 队列)` 维护，对 Texture 按 `(资源槽位, 子资源(mip, arrayLayer), 队列)` 维护（全部子资源状态一致时可折叠为整资源快路径，以支持 Mipmap 生成与跨 mip 拷贝等子资源并行状态）：跨队列不共享同一状态记录。`SharingMode::Concurrent` 资源在每个队列上独立跟踪并各自做 `before → after` 转换；`SharingMode::Exclusive` 资源跨队列使用时由 `queueOwnershipTransfer` 的 release/acquire 对完成所有权转移，转移后旧队列状态失效。
- 跨队列共享资源必须在 `TextureDesc/BufferDesc` 中声明 `SharingMode`，或由专家显式调用 `ResourceBarrier` / 跨队列同步接口。
- `automaticBarriers == Disabled` 时，RHI 不得插入任何自动屏障；手动模式不得偷偷插入。手动模式下**同状态写后写/写后读**（含存储/UAV 写、`CopyDst`/`ResolveDst`、跨 Pass 清屏与附件写）同样需要调用者显式屏障，RHI 不得把"状态相同"当作"无需同步"；RenderPass 内附件的连续写仍不得插入屏障。
- `automaticBarriers == Enabled`（或 `Inherit` 且 Device 默认开启）时，用户显式屏障仍按调用位置保留并同步更新全局状态表，不得静默丢弃。经 `BindlessHeap` 间接访问的资源不参与自动屏障推断，须由调用者通过显式屏障完成状态转换（见 5.14 契约 12、4.16）。
- 同一资源的同状态连续写或跨 Pass 写-读（`StorageWrite`/`StorageReadWrite`/AS 写/UAV、`CopyDst`、`ResolveDst` 及 Pass 外清屏与后续 `BeginRenderPass`）在自动模式下必须由 RHI 插入执行/内存/UAV 屏障；仅当两次用途均为只读时才可省略。固定功能附件（`RenderTarget`/`DepthWrite`/`DepthReadWrite`）在 RenderPass 内的连续写由绘制顺序保证，不得插入屏障。
- Resolve 的自动映射：`ResolveSrc`/`ResolveDst` 专用于 Pass 外显式 `ResolveTexture`（后端若不区分可映射到 `CopySrc`/`CopyDst`，状态表仍以专用态记录，避免与普通拷贝混淆）；Pass 内 `RenderPassAttachment::resolveView` 的隐式解析目标按 `RenderTarget`（颜色）或 `DepthWrite`/`DepthReadWrite`（深度/模板）处理，源附件保持其 Pass 内附件状态，避免与 Vulkan 隐式解析布局要求冲突（D3D12 后端在 `EndRenderPass` 内部完成临时状态适配并在结束前恢复调用者视角状态）。
- `BeginRenderPass` 中 `readOnly=true` 的深度/模板附件使用 `DepthRead`；`readOnly=false` 的深度/模板附件在 Pass 入口统一使用 `DepthReadWrite`（手动模式下入口前置状态为 `DepthWrite` 或 `DepthReadWrite` 均等价兼容）；`DepthWrite` 专用于 Pass 外 `ClearDepthStencil` 或明确只写场景。
- 同一次 Submit 中混用自动模式与手动模式的 CommandList 属配置错误：全局表无法可靠推断，Debug 层返回 `ValidationFailed`。
- 未声明 `initialState` 的资源首次被使用时，按 `Undefined` 处理并丢弃旧内容；若随后使用 `LoadOp::Load` 读取，Debug 层告警（内容未定义）。
- Debug 构建下校验：缺失屏障、非法状态、自动/手动混用冲突、跨队列未声明共享、同一资源读写冲突未解决。
- 提交期的解析结果必须确定性：相同录制内容与相同提交顺序产生相同屏障序列，便于回放与对比测试。

**资源状态转换表（自动模式核心）：**

| 用途 | 目标状态 | 典型来源 | 备注 |
|---|---|---|---|
| VertexBuffer | VertexBuffer | Undefined/CopyDst/Common | 自动插入 |
| IndexBuffer | IndexBuffer | Undefined/CopyDst/Common | 自动插入 |
| ConstantBuffer | ConstantBuffer | Undefined/CopyDst/Common | 自动插入 |
| ShaderRead | ShaderRead | CopyDst/Common | 纹理采样 |
| StorageRead | StorageRead | ShaderRead/Common | 只读 SSBO/纹理 |
| StorageWrite | StorageWrite | ShaderRead/Common | 只写 SSBO/纹理；写后需转 ShaderRead 才能采样 |
| StorageReadWrite | StorageReadWrite | ShaderRead/Common | 读写同一资源（原子计数、原地累加）；连续写需 UAV/内存屏障 |
| RenderTarget | RenderTarget | Undefined/Common/Present | BeginRenderPass 及 Pass 外 ClearRenderTarget 使用 |
| DepthRead（只读深度） | DepthRead | Undefined/Common | 需 `RenderPassAttachment.readOnly=true`，且 `depthWrite=false` |
| DepthWrite | DepthWrite | Undefined/Common | Pass 外 ClearDepthStencil 及只写深度场景（手动模式与 Pass 入口 DepthReadWrite 兼容） |
| DepthReadWrite | DepthReadWrite | Undefined/Common | `BeginRenderPass(readOnly=false)` 默认深度附件状态 |
| ResolveSrc | ResolveSrc | RenderTarget/Common | Pass 外显式 `ResolveTexture` 源 |
| ResolveDst | ResolveDst | Undefined/Common | Pass 外显式 `ResolveTexture` 目标（Pass 内 `resolveView` 按 `RenderTarget`/`DepthReadWrite` 处理） |
| CopySrc | CopySrc | Common/ShaderRead | 回读前 |
| CopyDst | CopyDst | Common/ShaderRead | 上传后需转读取状态 |
| IndirectArgument | IndirectArgument | CopyDst/Common | 间接绘制参数 |
| AccelerationStructureWrite | AccelerationStructureWrite | Undefined/AccelerationStructureRead | 见 4.20 |
| AccelerationStructureRead | AccelerationStructureRead | AccelerationStructureWrite | 见 4.20 |
| Present | Present | RenderTarget | SwapChain 专用 |

新建资源的初始状态仅允许 `Undefined` 或 `Common`（见 5.10，外部导入纹理 `NativeTextureImportDesc` 除外）；自动模式在首次使用时插入从初始状态到目标状态的屏障。跨队列共享必须显式声明。AS 的详细状态转换与 before/after 见 4.20，本节只给出通用条目。

**`ResourceState` 跨 API 映射（后端翻译参考）：**

| RHI 抽象状态 | D3D12 映射 | Vulkan 映射（Sync2） | Metal 映射 |
| --- | --- | --- | --- |
| `CopySrc` | `D3D12_RESOURCE_STATE_COPY_SOURCE` | `TRANSFER_READ` + `TRANSFER_SRC_OPTIMAL` | 自动 Hazard Tracking |
| `CopyDst` | `D3D12_RESOURCE_STATE_COPY_DEST` | `TRANSFER_WRITE` + `TRANSFER_DST_OPTIMAL` | 自动 Hazard Tracking |
| `ShaderRead` | `PIXEL_SHADER_RESOURCE \| NON_PIXEL_SHADER_RESOURCE` | `SHADER_READ` + `SHADER_READ_ONLY_OPTIMAL` | `useResource(..., Read)` |
| `StorageWrite` / `StorageReadWrite` | `D3D12_RESOURCE_STATE_UNORDERED_ACCESS` | `SHADER_WRITE`（读写另加 `SHADER_READ`）+ `GENERAL` | `useResource(..., Write)` + `MTLBarrier` |
| `RenderTarget` | `D3D12_RESOURCE_STATE_RENDER_TARGET` | `COLOR_ATTACHMENT_WRITE` + `COLOR_ATTACHMENT_OPTIMAL` | RenderPassDescriptor |
| `DepthWrite` / `DepthReadWrite` | `D3D12_RESOURCE_STATE_DEPTH_WRITE` | `DEPTH_STENCIL_ATTACHMENT_WRITE` + `DEPTH_STENCIL_ATTACHMENT_OPTIMAL` | RenderPassDescriptor |
| `IndirectArgument` | `D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT` | `INDIRECT_COMMAND_READ` | 自动 Hazard Tracking |
| `AccelerationStructureWrite` | `D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE` | `ACCELERATION_STRUCTURE_BUILD` + `AS_WRITE` | `MTLAccelerationStructure` Build（本版本不接入） |
| `AccelerationStructureRead` | `D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE` | `RAY_TRACING_SHADER \| COMPUTE_SHADER` + `AS_READ` | `useResource(..., Read)`（本版本不接入） |

- **批合并**：提交期（自动模式）或上层帧图编译期对同一批次内相邻屏障合并为单次 `vkCmdPipelineBarrier2` / `ResourceBarrier` 调用。
- **写后写强同步**：上表中写状态（`StorageWrite`、`StorageReadWrite`、`AccelerationStructureWrite`、`CopyDst`）即使前后枚举相同也必须发射 Execution + Memory / UAV 屏障（C-48）。

### 4.3 多线程命令录制

- 每个线程持有独立 CommandList，录制期间不共享。
- CommandList 不跨线程并发使用；`Begin/End/Reset` 必须在同一线程（或由外部同步保证互斥）。
- `Queue::Submit` 内部串行化；确定性提交顺序需由调用者使用单一提交线程或外部锁保证。
- 资源创建线程安全；销毁通过延迟回收避免竞争。
- 资源状态表在提交期访问，需内部加锁或分片；录制期不触碰全局表。
- 命令列表池按线程或按帧持有，避免跨线程归还时的锁竞争；归还前必须已 `Reset` 或处于可复用状态。
- 调试标签、push constant 等录制期数据必须由 CommandList（IR）自己拷贝，禁止引用调用者栈上临时数据。由于 `End()` 只产出 IR、由 `Submit` finalize，**`SetPushConstants` 不得享有"调用返回后即可失效"的例外**，必须拷贝至 IR。
- **按线程独占的命令上下文**：推荐每个工作线程/帧槽持有一个 `CommandContext`（5.19），由其持久化命令池分配 Primary/Secondary CommandList，并在 `BeginFrame` 按 token 水位批量回收，录制路径不访问任何全局可变状态。
- **RenderPass 内并行录制**：同一 RenderPass 的绘制可拆分给多个线程分别录制 `CommandListLevel::Secondary` 命令列表（继承 Primary 的附件格式/`sampleCount`/`renderArea`），最终由 Primary 在 `InsideRenderPass` 状态下调用 `ExecuteSecondary` 按确定顺序汇入（见 5.3）。
- **跨后端回退**：后端原生支持次级命令缓冲时直接映射（Vulkan `VK_COMMAND_BUFFER_LEVEL_SECONDARY`、D3D12 Bundle/多 CommandList 拼接）；不支持时（如 Metal 或受限驱动）由 RHI 在 Secondary 中录制 IR，并在 `ExecuteSecondary` 时于 Primary 内按序展开，对调用者透明。

### 4.4 帧模型与帧内资源

推荐"帧内 N 帧并行"（`N = min(swapchainImageCount, DeviceDesc.framesInFlight, 3)`），CPU 录制与 GPU 执行重叠：

```
frame f:
  device.WaitForToken(frameToken[f % N], timeout)  // 等 N 帧前的 GPU 工作完成（token 缺失时跳过）
  resetFramePools(f % N)            // CommandList、绑定集、暂存缓冲、查询池
  AcquireResult acq; swapchain.AcquireNextImage(acq, 1000000000ull) // FIFO 下使用有限阻塞超时（如 1s）；Timeout/NotReady 跳过本拍重试
  begin command lists
  upload.Flush(list)                // 仅 Recording 状态可 Flush
  record command lists
  list.PrepareForPresent(swapchain.GetHandle(), acq.imageIndex) // 声明呈现转换
  end command lists
  queue.Submit({ .commandLists = lists,
                 .waitTokens = { acq.imageReady } }, &frameToken[f % N])
  present(queue, acq.imageIndex, frameToken[f % N])
```

约束：

- 每帧独占一组 CommandList、BindingSet、暂存缓冲与常量缓冲；禁止跨帧复用未完成的资源。
- 帧资源池的回收以 `frameToken[]` 为准（经 `Device::IsTokenComplete` 判定），与 4.1 的延迟销毁协议一致，但可整批回收；帧槽只保存 token 值，不保存 `Fence*`。
- `AcquireResult.imageReady` 必须作为该帧首次提交的首个 `waitTokens`，否则可能撕裂或写入未就绪图像。
- `frameToken[]` 按 `N` 预置为无效 token（首次使用不等待）；`N` 变化（Resize 导致图像数变化）时必须先 `WaitIdle` 或等待全部旧帧槽 token 完成，之后才能重建帧槽；禁止直接丢弃仍有在飞工作的旧槽。
- 使用 `TransientResourcePool` 时：`BeginFrame` 在 `resetFramePools` 之前调用，随后必须调用 `DeclarePasses(passCount)` 声明本帧 pass 总数；`EndFrame` 在该帧 `Submit` 之后、下一帧 `BeginFrame` 之前调用；跨帧复用由帧 token 把关（见 5.15）。
- 上传暂存使用环形缓冲或按提交追踪的暂存块：在两阶段 IR 模型（4.2）下，`UploadManager::Flush(list)` 仅向 IR 录制拷贝命令，暂存缓冲不得在 `Flush` 返回时立即销毁，必须延续至对应 `CommandList` 完成 `Queue::Submit` 后再按该次提交的队列时间线水位进入 4.1 延迟销毁队列（Q-160）。
- 瞬态纹理（后处理临时目标）优先使用 `TransientResourcePool`；`Caps.memoryAliasing=false` 时退化为按帧回收的独立资源池，不进入 4.1 的独立销毁路径。
- 允许在同一逻辑帧内提交多次（如先 Compute 后 Graphics），每次提交都必须显式建立 `waitTokens` 依赖。

### 4.5 上传与回读时序

```mermaid
sequenceDiagram
    participant CPU
    participant UploadManager
    participant GPU

    CPU->>UploadManager: UploadBuffer(data)（拷贝到暂存）
    CPU->>UploadManager: Flush(list)（插入 Copy + 状态转换）
    Note over CPU,UploadManager: record Draw（必须在 Flush 之后）
    CPU->>UploadManager: Submit
    UploadManager->>GPU: 执行 Copy
    Note over GPU: 执行 Draw
    CPU->>GPU: Device::WaitForToken(token, timeoutNs)
    Note over CPU,GPU: 此时才可假设数据可见
```

可见性规则：

1. `Upload*` 返回只代表"数据已进入 RHI 暂存"，不代表 GPU 可见。
2. `Flush` 必须在 `BeginRenderPass` 之前或独立 Copy 段落中调用；禁止在 RenderPass 内部调用 `ResourceBarrier`/`ResourceBarriers`。
3. 同一资源若在同一提交中先 Flush 后使用，RHI 在提交期插入 `CopyDst → 使用状态` 的屏障。
4. 回读路径相反：纹理回读走 `CopyTextureToBuffer`（或 `ReadbackManager::Enqueue` 指定 `texture`），缓冲回读走 `CopyBuffer`（或 `ReadbackManager::Enqueue` 指定 `srcBuffer`/`srcOffset`/`srcSize`）→ 提交 → `Register(token, ticket)` → `ticket` 完成后 `WaitFor` 拷贝到用户内存；在 ticket 完成前读取是数据竞争。
5. 回读延迟以帧计（通常 N-2 帧，例如在 `framesInFlight` 帧槽复用时以 `timeoutNs == 0` 非阻塞收割），避免 `Device::WaitForToken` 阻塞渲染线程。

### 4.6 管线与绑定集缓存

- **Pipeline 缓存键**：`PipelineDesc` 的规范化字节序列（`debugName` 排除、span 按内容展开、句柄按 `(deviceId, index, generation)` 规范化，避免槽位复用导致缓存串味）。命中缓存返回同一底层 Pipeline，引用计数 +1。
- **着色器变体**：由上层按宏/关键词生成多个 `Shader`；RHI 不做宏展开与变体管理，只按描述缓存。
- **绑定集池**：由渲染器或上层池管理，按 `BindingLayout` 分组复用；RHI 只保证创建/销毁正确，不强制池化。`Caps.poolBindingSets` 表示后端是否支持描述符复用优化。
- **缓存失效**：`BindingLayout`/`PipelineLayout`/`Shader` 销毁时，所有依赖其缓存条目必须同时失效；Debug 层在仍有 Pipeline 引用时拒绝销毁。
- **缓存上限**：Pipeline 缓存需有容量上限与 LRU 淘汰，避免长时间运行内存膨胀；淘汰只释放未被引用的底层对象。
- **热重载**：Shader 重编译产生新 `Handle<Shader>`，旧 Pipeline 继续有效直到被替换与回收；不得原地修改已创建的 Pipeline。

### 4.7 错误处理与诊断

- 创建类接口返回 `Result`，不抛异常作为主路径，统一标记 `[[nodiscard]]`。
- 致命错误进入 Device 错误状态，除释放路径（`WaitIdle`/`Shutdown`/`Destroy`）外后续调用快速失败并返回 `GetLastError().code`。致命错误集合固定为 `DeviceLost` 与 `InternalError`；`OutOfMemory` 等单次失败不改变 Device 状态。错误通过 `GetLastError()`（按值返回）与 Debug 层输出，禁止返回指向内部状态的裸指针。
- Debug 层提供资源命名（通过 `Desc::debugName`）、调试标签、验证层接入。
- 录制类命令（`Draw*`/`Dispatch*`/`Set*`/`Copy*`）返回 `void`，无法逐调用返回错误；其合法性违规统一通过 Debug 层诊断暴露（Debug 构建），Release 下未定义。需要可编程错误反馈的接口必须返回 `Result`；`GetLastError()` 仅反映本节列出的致命错误。
- `DebugLayer` 的所有接口均可从任意线程调用，内部必须加锁保护环形缓冲；`GetRecentDiagnostics` 返回的 span 在下次诊断写入前有效，**并发写入时可能失效**，调用者应在同一临界区/无并发写入期消费或立即拷贝；`Diagnostic::message` 在 span 生命周期内有效。

```cpp
enum class Severity : uint32_t { Info, Warning, Error };

struct Diagnostic {
    Severity severity = Severity::Info;
    const char* category = "";   // "barrier" / "binding" / "upload" / "validation"
    std::string message;
};

class DebugLayer {
public:
    virtual bool IsValidationEnabled() const = 0;
    virtual void ReportMessage(Severity severity, const char* category, const char* message) = 0;
    virtual std::span<const Diagnostic> GetRecentDiagnostics() const = 0; // 环形缓冲
    virtual void ClearDiagnostics() = 0;
};
```

约束：

- Release 构建中 `DebugLayer` 可退化为 no-op，接口仍存在；不得因关闭验证而改变合法路径的行为。
- 错误信息必须包含对象 `debugName`（若有）、资源类型、期望状态与实际状态、发生位置（录制/提交）。
- `DeviceLost` 是终态：已创建句柄全部失效，渲染器必须销毁 Device 并重建；不得尝试在丢失设备上继续提交。
- 同一类验证错误在每帧内按 category 去重，避免日志风暴。
- `GetLastError()` 只保留进入致命状态时的首个致命错误；可恢复错误通过 DebugLayer 诊断通道输出。
- 异步管线编译失败必须携带后端编译日志、`PipelineDesc` 摘要与着色器 `debugName`，category 为 `pipeline`。
- 查询未就绪、缓存 blob 拒绝、统计开关状态变化必须输出一次性诊断（category 分别为 `query`/`cache`/`stats`），不得静默吞掉。

### 4.8 性能原则

- 批处理：上传、屏障、绑定尽量合并。
- 池化：命令列表、绑定集、临时缓冲池化复用。
- 管线缓存：Pipeline 创建成本高，按描述符缓存。
- Bindless 可选：`Caps.bindless` 为真时，允许资源池 + ID 索引路径。
- 受控快路径需明确边界与关闭方式，性能指标可观测（见 7.3）。
- 描述符更新、push constant 与绘制调用尽量批内聚，减少状态切换。
- 避免在帧循环中 `WaitIdle`、逐资源 token 等待与同步上传。
- 查询按 Pass 粒度成对写入时间戳，禁止逐 Draw；遮挡查询按帧环形池复用。
- 异步管线编译限制后台并发并区分关键/非关键管线；关键管线首帧同步编译。
- 统计只做原子计数与轻量采样，不在热路径分配内存或格式化字符串；关闭时零开销。

### 4.9 生命周期矩阵

| 对象 | 创建者 | 销毁接口 | 延迟回收依据 | 可复用条件 |
|---|---|---|---|---|
| Adapter | `EnumerateAdapters` | 无（值对象） | — | — |
| Device | `CreateDevice` | `Device::Shutdown`（先 `WaitIdle`） | 全部队列空闲 | 重建后为新 DeviceId |
| Buffer/Texture | Device | Device::Destroy | 销毁时各队列已提交水位（逐队列） | 各队列 token 完成 |
| BufferView/TextureView | Device | Device::Destroy | 随源资源 | 源资源 Destroy 时句柄失效；底层随源回收 |
| Sampler | Device | Device::Destroy | 通常无需 GPU 等待；被 `BindingLayout::immutableSampler` 引用时拒绝；仍统一延迟 | CollectGarbage 且无引用 |
| Shader | Device | Device::Destroy | 通常无需 GPU 等待；被 Pipeline / RayTracingPipeline 引用时拒绝 | CollectGarbage 且无引用 |
| BindingLayout / PipelineLayout | Device | Device::Destroy | 无 GPU 资源；被 Pipeline / RayTracingPipeline / BindingSet 引用时拒绝 | CollectGarbage 且无引用 |
| Pipeline / BindingSet | Device | Device::Destroy | 引用计数 + 队列 token 水位；Compiling 可取消 | 所有相关 token 完成且无引用 |
| QueryPool | Device | Device::Destroy | 使用该池的提交 token | 所有使用该池的 token 完成 |
| CommandList | Device | Device::Destroy | 引用它的全部提交 token 中最大者 | 所有 token 完成 |
| CommandContext | `CreateCommandContext` | `CommandContext::Shutdown`（或析构） | 所属全部池化 CommandList 的 `SubmissionToken` | — |
| CommandList（池化，经 CommandContext） | CommandContext | 归还命令池；`Shutdown` 时统一 `Device::Destroy` | `FinalizeAndTrack` 绑定的 `SubmissionToken` | token 完成后在 `BeginFrame` 批量 `Reset` 复用 |
| BindingSet（DescriptorCache 托管） | DescriptorCache | 帧槽淘汰 / 池轮转（`CollectExpiredSets`） | `TrackSetSubmission` 绑定的 token + `maxIdleFrames` | 内容哈希与句柄代际完全一致时命中复用 |
| Buffer/Texture（ResourcePool 托管） | ResourcePool | 归还空闲池；`TrimUnused` 冷裁剪；`Shutdown` 销毁 | `Release*` 传入的全部队列 `SubmissionToken` | 所有使用队列 token 完成 |
| Fence | Queue（内部时间线） | 无（随 Device::Shutdown） | — | — |
| SwapChain | Device（经 `CreateSwapChain`） | Device::Destroy | Present 完成 | Resize/重建 |
| BindlessHeap | Device | Device::Destroy | 引用该堆的提交 token + 槽位 Free 水位 | 所有 token 完成 |
| TransientResourcePool | Device | Device::Destroy（活动帧先强制收尾） | 帧 token + 旧帧全部队列完成 | 下一帧 BeginFrame 前 |
| AccelerationStructure | Device | Device::Destroy | 构建/引用 token 水位 | 所有相关 token 完成 |
| ShaderBindingTable | Device | Device::Destroy | 引用该 SBT 的提交 token | 所有 token 完成 |
| RayTracingPipeline | Device | Device::Destroy | 引用计数 + 队列 token 水位；被存活 SBT 引用时拒绝 | 所有相关 token 完成且无引用 |
| UploadManager | Device | 无（随 Device） | Device 生命周期 | — |
| ReadbackManager | Device | 无（随 Device） | Device 生命周期；未完成 ticket 随 Device 失效 | — |
| DebugLayer | Device | 无（随 Device） | Device 生命周期 | — |
| Stats / Caps | Device | 无（值快照） | — | — |

### 4.10 线程安全矩阵

| 对象/操作 | 线程安全 | 说明 |
|---|---|---|
| EnumerateAdapters | 是 | 无副作用，可并发 |
| CreateDevice | 否 | 同一适配器的创建串行化；可跨适配器并发 |
| Device::WaitIdle / Shutdown | 否 | 调用前须停止提交；Shutdown 幂等但仍需串行 |
| Device::Create* | 是 | 内部槽位池加锁/分片 |
| Device::MapBuffer / UnmapBuffer | 否 | 同一 Buffer 须外部串行；不同 Buffer 可并发 |
| Device::Destroy | 是 | 记录水位并进入延迟回收 |
| Device::CollectGarbage | 是 | 内部串行化 |
| Device::GetCommandList | 是 | 返回 Device 拥有的稳定指针；句柄销毁后立即失效 |
| Device::GetSwapChain | 是 | 返回 Device 拥有的稳定指针；句柄销毁后立即失效 |
| Device::GetLastError / IsTokenComplete / WaitForToken / GetFormatInfo / GetBufferInfo / GetTextureInfo | 是 | 只读快照/阻塞等待；按值返回，无裸指针；`WaitForToken` 可被多线程并发调用 |
| Device 只读查询与子对象指针获取（`GetId`/`IsLost`/`GetAdapterInfo`/`GetNativeHandle`/`GetReflection`/`GetPipelineStatus`/`GetQueue`/`GetUploadManager`/`GetReadbackManager`/`GetDebugLayer`/`GetBindlessHeap`/`GetTransientPool`/`GetRayTracingPipeline`/`GetShaderBindingTable`） | 是 | 只读快照或返回 Device 拥有的稳定指针；对应句柄销毁后指针立即失效 |
| Device::CreateSwapChain | 是 | 由后端创建并注册进 Device 槽位表；同一 `nativeSurface` 不可重复建链 |
| Device::QueryExtension / WrapNativeTexture | 否 | 平台适配层在帧外调用；不得与相关资源销毁并发 |
| DebugLayer 全部接口 | 是 | 内部加锁保护诊断环形缓冲 |
| CommandList 录制 | 否 | 单线程独占；不得跨线程并发 |
| CommandList（Secondary）录制 / `ExecuteSecondary` | 否 | 每个 Secondary 由单一工作线程独占录制；`ExecuteSecondary` 由持有 Primary 的线程按确定顺序调用 |
| CommandContext 实例操作 | 否 | 严格归属单一线程或任务切片，内部不加锁（见 5.19） |
| DescriptorCache::AcquireOrUpdateSet / AcquireStageSplitSet / TrackSetSubmission | 是 | 内部加锁或分片；`BeginFrame` / `CollectExpiredSets` / `Shutdown` 由帧调度线程串行调用 |
| ResourcePool::Acquire* / Release* | 是 | 内部池化表加锁；`AdvanceFrame` / `TrimUnused` / `Shutdown` 由帧调度线程串行调用 |
| Queue::Submit | 是 | 内部串行化；确定性顺序需外部提交线程 |
| Queue::GetQueueType / GetTimelineFence / GetLastSubmittedValue / GetCompletedValue | 是 | 只读查询/原子时间线水位读取，`CollectGarbage` 可并发访问 |
| Queue::WaitIdle | 否 | 仅初始化/关闭/重建路径串行调用 |
| Fence::GetCompletedValue / GetLastSignaledValue / Wait | 是 | 原子只读时间线值与可并发阻塞等待（仅后端/诊断借用） |
| UploadBuffer/UploadTexture | 是 | 内部暂存分配加锁/线程局部池 |
| UploadManager::Flush | 否 | 对同一 CommandList 需独占 |
| UploadManager::GetPendingBytes | 是 | 原子只读计数 |
| ReadbackManager::Enqueue | 否 | 对同一 CommandList 需独占 |
| ReadbackManager::Register | 否 | 写入调用者持有的 ticket；同一 ticket 不可并发，不同 ticket 可并发 |
| ReadbackManager::WaitFor | 是 | 只读 ticket token 与独立 staging buffer |
| BindingSet 使用 | 是 | 创建后不可变 |
| BindlessHeap::Allocate / Free | 是 | 内部计数与 free list 加锁；`Free` 需传全部使用队列的 token |
| BindlessHeap::Write* | 部分 | 不同槽位可并发；同一槽位需外部互斥；不得更新在飞读取的槽位 |
| ShaderBindingTable::UpdateLocalData | 否 | 与引用该 SBT 的提交互斥；仅 `allowLocalDataUpdate=true` 时可用 |
| TransientResourcePool::BeginFrame/EndFrame | 否 | 帧级串行；同一池不得并发开帧 |
| TransientResourcePool::DeclarePasses | 否 | `BeginFrame` 后、任何 `Acquire*` 前调用一次 |
| TransientResourcePool::Acquire* | 否 | 依赖当前帧的区间分配状态 |
| TransientResourcePool::BeginPass / EndPass | 否 | 帧调度线程串行调用（仅作括号校验与调试；多线程并行录制 Pass 时可在调度线程集中调用或省略） |
| TransientResourcePool::GetPeakBytes / GetBudgetBytes | 是 | 只读遥测/配置值 |
| CreateAccelerationStructure / CreateRayTracingPipeline / CreateShaderBindingTable | 是 | 内部槽位池与管线缓存加锁 |
| GetAccelerationStructureBuildSizes | 是 | 只读；不分配 GPU 资源 |
| GetAccelerationStructure / GetAccelerationStructureCompactedSize | 是 | 只读；对象指针与 Device 同生命周期，Destroy 后句柄失效 |
| AS/SBT/RT 管线只读查询接口（`GetType/GetSize/GetDeviceAddress/IsBuilt/GetRecordCount/GetRecordStride/GetStatus/GetGroupCount/GetGroupType` 等） | 是 | 只读快照；Destroy 后句柄失效 |
| ShaderBindingTable::WriteRecord / Build | 否 | 同一 SBT 串行；不同 SBT 可并发 |
| AS 构建/光追命令录制（CommandList） | 否 | 与 CommandList 录制同线程 |
| Pipeline 创建 | 是 | 内部缓存加锁；同一描述并发创建返回同一对象 |
| CreatePipelineAsync / WaitPipelineReady | 是 | 后台线程执行；等待可超时 |
| GetQueryResults(timeoutNs=0) | 是 | 只读已提交查询池；非阻塞轮询 |
| GetQueryResults(timeoutNs>0) | 是 | 阻塞调用线程，禁止渲染线程使用 |
| QueryPool 写入（CommandList） | 否 | 与 CommandList 录制同线程 |
| GetStats / ResetStats | 是 | 原子计数/轻量采样，不阻塞 GPU |
| GetPipelineCacheBlob | 是 | 内部串行化快照 |
| SetPipelineCacheBlob | 否 | 仅初始化阶段、任何管线创建前调用 |
| GetCaps/QueryFormatSupport | 是 | 只读快照 |
| SwapChain::AcquireNextImage / Present / Resize / SetPresentMode | 否 | 外部串行化（通常只在呈现线程调用；`Resize` 仅帧边界） |
| SwapChain 只读查询（`GetFormat/GetExtent/GetImageCount/GetImage/GetImageView/GetPresentMode/GetHandle`） | 是 | 只读快照；不得与 `Resize` 并发 |

### 4.11 最小绘制闭环

M2 最小绘制需验证以下闭环：

```mermaid
flowchart TD
    CreateRes["CreateBuffer / Texture"]
    CreateView["CreateTextureView (如需非默认视图)"]
    Upload["UploadManager::Upload*"]
    Begin["CommandList::Begin"]
    Flush["Flush (Recording 状态)"]
    CreateLayout["CreatePipelineLayout / BindingLayout"]
    CreatePipe["CreatePipeline / BindingSet"]
    Acquire["AcquireNextImage (得到 imageIndex + imageReady)"]
    Draw["BeginRenderPass → SetViewport → SetPipeline → SetBindingSet → Draw"]
    EndRP["EndRenderPass"]
    Prep["PrepareForPresent(swapChain, imageIndex)"]
    EndCL["End"]
    Submit["Queue::Submit (waitTokens={imageReady}，得到 SubmissionToken token)"]
    Present["Present(queue, imageIndex, renderComplete = token)"]
    Wait["Device::WaitForToken(token, timeoutNs)"]

    CreateRes --> CreateView --> Upload --> Begin --> Flush --> CreateLayout --> CreatePipe --> Acquire --> Draw --> EndRP --> Prep --> EndCL --> Submit --> Present --> Wait
```

闭环必须满足：

- 全流程不出现后端原生类型。
- 上传数据在 Draw 前可见（由 Flush + 提交屏障保证）。
- 同一份录制代码可在 Null 后端重放并通过契约断言。
- 资源释放走延迟销毁，`WaitForToken` 后 `CollectGarbage()` 可回收全部临时对象。

### 4.12 查询与统计

**查询时序：**

```mermaid
flowchart TD
    CreateQP["CreateQueryPool (per frame, 环形复用)"]
    ResetQP["CommandList::ResetQueryPool"]
    WriteQ["WriteTimestamp / BeginQuery..EndQuery"]
    SubmitQ["End → Submit → SubmissionToken"]
    CheckQ["Device::IsTokenComplete(token)"]
    GetQ["Device::GetQueryResults(pool, first, out, timeoutNs=0)"]
    ReadQ["out[i].available == true 时读取 value"]

    CreateQP --> ResetQP --> WriteQ --> SubmitQ --> CheckQ --> GetQ --> ReadQ
```

- 查询池按帧环形复用：第 N 帧的结果在 `N + framesInFlight` 帧后才读取，避免等待。
- 时间戳成对写入（Pass 开始/结束），差值即 Pass GPU 时间；禁止逐 Draw 写时间戳。
- 遮挡查询结果用于 CPU 侧可见性判断时，至少延迟一帧，禁止同步等待。
- 统计计数：`drawCalls`/`barriers` 在提交期 finalize 时累加，确保被丢弃的录制内容不污染统计；`uploadFlushes`/`uploadBytes` 在 `Flush` 被接受时累加。
- `FrameStats` 在帧开始时重置；`ResetStats` 只用于基准分段，不参与运行时逻辑。
- 统计与查询不得改变渲染路径：关闭统计只影响计数，关闭查询只影响结果可用性。

### 4.13 异步管线编译

状态机：`Compiling → Ready | Failed`。

```cpp
Handle<Pipeline> p;
if (device.CreatePipelineAsync(desc, p).ok()) {
    // 本帧不绑定；p 处于 Compiling
    // 后续帧轮询 GetPipelineStatus(p)
}
```

规则：

1. 异步请求按规范化 `PipelineDesc` 合并：相同描述只编译一次，各调用方获分配独立的 `Handle<Pipeline>` 句柄并共享同一底层编译条目与引用计数。
2. 编译在 RHI 线程池执行，并发度受 `Caps`/配置限制；默认不超过硬件并发数的一半，避免抢占渲染线程。
3. `Caps.asyncPipelineCompile==false` 时 `CreatePipelineAsync` 返回 `Unsupported`，不得静默降级为同步阻塞。
4. `Compiling` 状态的 Pipeline 不得 `SetPipeline`；Debug 层报 `ValidationFailed`，Release 下行为未定义。
5. `Failed` 状态保留错误诊断，句柄仍需 `Destroy`；不得自动重试，避免失败风暴。
6. `Destroy` 一个 `Compiling` 的 Pipeline 允许：立即解除该句柄的对外逻辑引用并递减底层编译条目的引用计数，不得阻塞调用线程；仅当引用计数归零时才真正标记取消并在编译完成后丢弃结果，不得影响共享同一编译条目的其他调用方。
7. `CreatePipeline`（同步）遇到相同描述的 `Compiling` 条目时等待其完成，保证同步语义；等待必须有上限，超时返回 `Timeout`（见 5.2）。
8. 异步编译不改变资源生命周期规则：在 `Compiling` Pipeline 未被 `Destroy` 取消前，参与编译的 `Shader`/`PipelineLayout`/`BindingLayout` 不得销毁（Debug 层报 `ValidationFailed`）；若 Pipeline 已通过第 6 条取消，则其逻辑引用已解除，调用者随后可安全 `Destroy` 上述对象，底层对象由 RHI 内部引用计数延续至后台编译线程退出后释放。
9. 首帧启动时可同步编译关键管线，后台编译可选管线；由渲染器决定优先级，RHI 只提供状态与等待。

- 异步编译后台任务闭包仅允许通过 `std::weak_ptr` 引用内部缓存条目，禁止与条目持有的 `future` 形成 `std::shared_ptr` 强引用环导致关闭期内存泄漏（Q-162）。

### 4.14 管线缓存持久化

- `Caps.pipelineCachePersistence == false` 时 `GetPipelineCacheBlob`/`SetPipelineCacheBlob` 返回 `Unsupported`。
- `SetPipelineCacheBlob` 必须在创建任何管线（含 `CreatePipeline`/`CreatePipelineAsync`/`CreateRayTracingPipeline`）之前调用；设备运行中再次调用返回 `InvalidState`。
- `GetPipelineCacheBlob` 可在任意时刻调用，返回的是驱动当前缓存快照；建议在关闭或每 N 帧持久化一次。
- blob 与 `backendName + apiVersion + 驱动版本 + 设备标识 + RHI 版本` 绑定，落盘时必须附带这些元数据；任一不匹配则丢弃。
- blob 损坏、截断或跨后端复用：返回 `InvalidArgument`，随后以空缓存继续运行；缓存缺失只影响编译耗时，不影响正确性。
- 落盘采用"临时文件 + 原子重命名"，避免进程中断产生半写文件；限制 blob 最大尺寸并校验头部魔数/长度。
- 不加载来源不可信的 blob；加载前做长度与版本校验，禁止直接映射执行。

### 4.15 设备丢失恢复

检测：

- `Queue::Submit`、`SwapChain::AcquireNextImage`/`Present`、`Device::Create*`、`Device::WaitForToken`、`GetQueryResults` 返回 `DeviceLost`，或 `IsLost()==true`。
- 设备丢失是终态，不得在旧 Device 上继续录制或提交。

恢复协议（由渲染器驱动，RHI 不自动重建）：

1. 停止提交与呈现，丢弃所有 `SubmissionToken`；不得在旧 Device 上重试提交或等待 GPU 工作（`WaitIdle` 作为释放路径除外）。
2. 直接 `Device::WaitIdle()` + `Device::Shutdown()` 强制释放（`Shutdown` 负责释放包括 SwapChain 在内的全部对象）；无需再对丢失设备上的句柄调用 `Destroy`，也不得再提交。旧句柄全部视为失效，禁止再次使用。
3. 重新 `EnumerateAdapters` 并 `CreateDevice`；若 `Caps` 变化，渲染器需重新选择特性路径（见 5.0）。
4. 尝试加载同一驱动版本下的管线缓存 blob；驱动版本变化时直接丢弃。
5. 由渲染器的资源管理器按描述重建 Buffer/Texture/Sampler/Shader/Pipeline 等；RHI 不保存资源内容镜像。
6. 重建 SwapChain 与帧资源，重置 `frameIndex` 与统计基准。
7. 失败需退避并限制重试次数；连续丢失超过阈值应上报并进入降级/退出路径，禁止紧密循环重建。

约束：

- 设备丢失后 RHI 不得返回任何"部分成功"结果；查询结果整体不可用。
- 调试层在丢失后可继续输出诊断，但不得访问已释放的原生对象。
- 恢复过程中的错误必须可观测（日志/遥测），不得静默忽略。

---

### 4.16 Bindless 索引与描述符更新

```cpp
// Bindless 槽位状态独立于 Device 句柄槽位（4.1 的 SlotState）
enum class BindlessSlotState : uint8_t { Free, Bound, PendingFree };

Result BindlessHeap::Allocate(BindlessType type, BindlessIndex* out) {
    if (!out) return Result::Failure(ErrorCode::InvalidArgument);
    auto& pool = pools_[type];                      // 按类型独立槽位数组与 free list
    uint32_t slot = pool.PopFree();                 // free list 头部；空则 0
    if (slot == 0) return Result::Failure(ErrorCode::OutOfMemory);
    Slot& s = pool.slots[slot];
    s.state = BindlessSlotState::Bound;             // 已分配，允许尚未写入
    out->type = type;                               // 记录类型，参与 ABI 与校验
    out->slot = slot;
    out->generation = s.generation;
    out->heapId = heapId_;                          // 绑定所属堆，支持跨堆拒绝
    return Result::Success();
}

Result BindlessHeap::Free(BindlessIndex idx, std::span<const SubmissionToken> lastUses) {
    if (idx.slot == 0) return Result::Failure(ErrorCode::InvalidHandle);
    if (idx.heapId != heapId_) return Result::Failure(ErrorCode::ValidationFailed); // 跨堆索引拒绝
    auto& pool = pools_[idx.type];
    if (idx.slot >= pool.slots.size()) return Result::Failure(ErrorCode::InvalidHandle);
    Slot& s = pool.slots[idx.slot];
    if (s.state != BindlessSlotState::Bound || s.generation != idx.generation)
        return Result::Failure(ErrorCode::StaleHandle);
    for (const auto& t : lastUses) {
        if (!device_->IsIssuedQueueSubmitToken(t)) return Result::Failure(ErrorCode::InvalidArgument); // 排除未签发/跨设备及 SwapChain imageReady 凭据
    }
    s.state = BindlessSlotState::PendingFree;
    s.safeTokens.assign(lastUses.begin(), lastUses.end());  // 保存全部使用队列的 token
    s.generation++;                                 // CPU 侧立即失效
    pendingFree.push_back({idx.type, idx.slot});    // 记录 (type, slot) 以便归还到对应类型池
    return Result::Success();
}
// 回收：仅当全部 safeTokens 完成（Device::IsTokenComplete）后归还 free list
```

要点：

1. 着色器 ABI 采用 5.14 契约 10 的固定 4 数组布局：`slot` 是其所属类型数组的 32 位下标，`type` 决定数组；`generation` 只在 CPU 侧防止过期索引被写回，不参与着色器寻址。
2. 槽位复用必须等**全部使用队列**的 token 完成（`Device::IsTokenComplete`），不跨队列比较时间线数值（与 4.1 同一规则）。
3. 描述符更新有两条路径：
   - `bindlessUpdateAfterBind=false`：`Write*` 仅允许在无在飞提交引用该堆（或独立帧槽副本）时调用，CPU 侧暂存后于 `Submit` 时合并为一到多次描述符缓冲拷贝，并在首个使用者前插入可见性屏障；
   - `bindlessUpdateAfterBind=true`：`Write*` 直接落到描述符缓冲，RHI 在提交期为已就绪更新插入可见性屏障；更新只保证对**更新完成后录制**的提交可见，不得更新仍被在飞提交读取的槽位（调用者负责同步）。
4. 未 `Allocate` 或类型不匹配的写入立即拒绝；未写入槽位的读取语义由 `Caps.bindlessPartiallyBound` 决定（见 5.14 契约 6）。
5. 引用对象销毁不自动清空槽位；Debug 层在 `Destroy(TextureView/Sampler/Buffer)` 时检查是否仍被堆引用并告警。生产路径要求先 `Free` 或重写。
6. 槽位抖动（每帧分配/释放大量槽位）会放大描述符更新成本；推荐按帧/按材质批量持有，`Free` 集中在帧边界。
7. 经 `BindlessHeap` 间接引用的纹理/缓冲不纳入 4.2 的自动屏障推断；无论自动或手动模式，调用者在 Bindless 读取/写入前均须通过显式 `ResourceBarrier` 将目标资源转入 `ShaderRead`/`StorageRead`/`StorageWrite`/`StorageReadWrite`（同状态写后写亦须显式插入屏障），由全局状态表记录其最新状态以衔接后续常规渲染通道。

### 4.17 帧内瞬态资源与内存别名

```cpp
Result TransientResourcePool::AcquireTexture(const TransientTextureDesc& d, Handle<Texture>& out) {
    if (!frameActive_) return Result::Failure(ErrorCode::InvalidState);
    if (declaredPasses_ == 0) return Result::Failure(ErrorCode::InvalidState); // 必须先 DeclarePasses
    if (d.firstUse < 1 || d.lastUse < d.firstUse || d.lastUse > declaredPasses_)
        return Result::Failure(ErrorCode::InvalidArgument);
    if (d.desc.memory != MemoryType::GpuOnly) return Result::Failure(ErrorCode::InvalidArgument);
    if (d.desc.sharing != SharingMode::Exclusive) return Result::Failure(ErrorCode::InvalidArgument);
    if (Has(d.desc.usage, TextureUsage::Present)) return Result::Failure(ErrorCode::InvalidArgument);
    if (d.desc.initialState != ResourceState::Undefined) return Result::Failure(ErrorCode::InvalidArgument);
    if (liveTextures_ >= maxLiveTextures_) return Result::Failure(ErrorCode::OutOfMemory); // 硬上限（含 0 值语义）

    // 1) 在 [firstUse, lastUse] 内找可复用的空闲区间；找不到则从当前 block 切分
    Block* b = blocks_.FindFit(d.desc, d.firstUse, d.lastUse);
    if (!b) return Result::Failure(ErrorCode::OutOfMemory);   // 预算硬上限，不溢出

    // 2) 从 Device 槽位池借一个句柄，标记为 pool-owned
    Handle<Texture> h = device_->AllocateTextureSlot(b, d.desc);
    liveTextures_++;
    ownerHandles_.push_back(h);
    owners_.push_back({h, d.firstUse, d.lastUse});  // 区间记录，用于别名复用判定

    // 3) 自动模式下首用时由提交期屏障发射 Undefined → target；手动模式于首次显式 ResourceBarrier 或首用事件（取较早者）前仅插纯别名内存屏障（见 5.15 契约 8、4.17 要点 3）
    out = h;
    return Result::Success();
}

Result TransientResourcePool::EndFrame() {
    if (!frameActive_) return Result::Failure(ErrorCode::InvalidState);
    if (passActive_ != 0) return Result::Failure(ErrorCode::InvalidState); // BeginPass/EndPass 未配对
    // 通过 Device 内部槽位接口批量失效（非公共 API），不得直接改句柄副本
    device_->InvalidatePoolHandles(ownerHandles_);
    ownerHandles_.clear();
    owners_.clear();                               // 清除本帧区间记录
    // 按 4.1 逐队列捕获当前已提交水位；必须在所有使用瞬态资源的 Submit 之后调用
    pendingBlocks_.push_back({std::move(currentFrameBlocks_), CaptureAllQueueWatermarks(device_)});
    frameActive_ = false;
    passActive_ = 0;
    nextPass_ = 1;
    declaredPasses_ = 0;
    liveTextures_ = 0;
    liveBuffers_ = 0;
    return Result::Success();
}
```

要点：

1. **区间与同步图推导在渲染器**：池消费 `[firstUse, lastUse]` 与可选的 `DeclarePassSyncGraph(edges)` + `usePasses`，不做 pass 重排。未调用 `DeclarePassSyncGraph` 时退化为单队列线性全序（`1 → 2 → ... → N`）；多队列并行提交时，渲染器在 `DeclarePasses` 后、`Acquire*` 前调用 `DeclarePassSyncGraph(edges)` 传入真实执行同步边（同队列顺序边 + 跨队列信号量等待边），池基于 DAG 严格传递可达性要求两个复用资源的所有使用点满足严格的 `happens-before` 偏序关系才允许共享物理内存块。`firstUse/lastUse` 及 `usePasses` 必须落在 `[1, passCount]` 内，环路同步图返回 `ValidationFailed`，越界返回 `InvalidArgument`。
2. 内存按用途分 block（颜色/深度/存储/顶点索引）；同一 block 内用 best-fit 空闲链表切分，跨帧保留大 block 以避免反复申请。
3. 别名安全由三件事共同保证：区间不重叠才共享内存；每次复用在提交期由屏障解析器插入别名内存屏障：自动模式下在资源于 IR 中的**首次使用事件**之前合并发射 `Undefined → target` 状态转换，手动模式下仅发射纯别名内存屏障且必须位于复用资源于 IR 中的**首次显式 `ResourceBarrier` 或首次使用事件（取两者较早者）之前**（避免布局转换先于别名屏障执行引发数据竞争或验证错误，状态转换由调用者显式 `ResourceBarrier` 负责），不对已结束使用的资源追加回退转换；物理复用前等待旧帧 token 完成。`firstUse`/`lastUse` 用于帧内内存区间分配与冲突检测，`BeginPass`/`EndPass` 仅作括号校验与调试。
4. 别名资源的内容**从不保留**：`LoadOp::Load` 在首次使用被拒绝；`StoreOp` 可正常使用，但下一帧同内存可能被其他资源覆盖。
5. `EndFrame` 通过 Device 内部槽位接口批量递增代际（并连带失效由这些瞬态资源衍生的全部 `TextureView`/`BufferView` 句柄，随本帧物理块水位一并回收），继续使用得到 `StaleHandle`；`Device::Destroy` 对池拥有的资源句柄返回 `ValidationFailed`。
6. 预算为硬上限：超出返回 `OutOfMemory`，渲染器应缩小分辨率/降低画质，不得回退到直接 `CreateTexture`（会破坏预算可观测性）。
7. `GetPeakBytes()` 含对齐与碎片，用于容量规划；不承诺与 `Stats.memory` 完全一致。
8. 与手动屏障模式共存时，池仅在物理内存复用时插入纯别名内存屏障（不改变资源状态/布局），包括首次 `Undefined → target` 在内的全部状态转换均由调用者显式 `ResourceBarrier` 负责；自动模式下由 4.2 的状态表统一发射。

### 4.18 加速结构的生命周期与更新水位

AS 的状态机：`Empty → Building → Built → Updating → Built`；`Empty → Cloning/Compacting → Built` 用于 `CopyAccelerationStructure` 目标（提交时同样记录 `initialBuildQueue`/`initialBuildValue` 与 `lastWriteQueue`/`lastWriteValue`）。

```cpp
struct AccelerationStructureRuntime {
    Queue* initialBuildQueue = nullptr;  // 首次 Build/Clone/Compact 的提交队列（后续 Update 不覆写）
    uint64_t initialBuildValue = 0;      // 首次 Build/Clone/Compact 的队列时间线值
    uint64_t lastWriteValue = 0;         // 最近一次写操作（Build/Update/Clone/Compact）的队列时间线值
    Queue* lastWriteQueue = nullptr;
    uint32_t geometryKinds = 0;          // 创建时几何类型的位集，Update 不得改变
    uint32_t maxInstanceCount = 0;
};

// GPU 侧流水线引用校验：已有前置构建（含同提交内前置 Build/Update 命令），且同队列顺序/屏障、最近写操作已完成或跨队列 waitTokens 已覆盖 lastWriteValue。
// 注意：Queue::Submit 在解析 IR 前须预分配本次提交的目标 FenceValue，并在按命令顺序遍历到 Build/Update/Clone/Compact 时立即更新 lastWriteQueue/lastWriteValue（首次构建同步写入 initialBuildQueue/initialBuildValue），从而保证同提交内后续 DispatchRays/TLAS 构建可通过本函数校验；若同一 Submit 批次后续命令校验失败并触发回滚（见 4.2 第 6 步 / C-47），须同步恢复本批预更新的 AS 水位字段与 Clone 继承元数据，禁止残留未提交的 FenceValue。
bool CanReferenceOnGpu(const AccelerationStructureRuntime& s, Queue* useQueue,
                       std::span<const SubmissionToken> waitTokens) {
    if (s.lastWriteQueue == nullptr || s.lastWriteValue == 0) return false;
    if (useQueue == s.lastWriteQueue) return true; // 同队列按命令/提交顺序与屏障保证
    if (s.lastWriteQueue->GetCompletedValue() >= s.lastWriteValue) return true; // 仅当最近一次 Build/Update/Clone/Compact 均已完成时才无需传 waitTokens
    return HasSatisfyingWaitToken(waitTokens, s.lastWriteQueue, s.lastWriteValue);
}

// 首次构建完成性（对应 AccelerationStructure::IsBuilt()；惰性查询队列水位，单调置 true，不因后续在飞 Update 退回 false）
bool IsInitialBuildComplete(const AccelerationStructureRuntime& s) {
    return s.initialBuildQueue != nullptr && s.initialBuildValue != 0 &&
           s.initialBuildQueue->GetCompletedValue() >= s.initialBuildValue;
}

// CPU 侧全写完成性校验（仅用于 GetAccelerationStructureCompactedSize 或回收源 AS）
bool IsBuildCompleteOnCpu(const AccelerationStructureRuntime& s) {
    return IsInitialBuildComplete(s) && s.lastWriteQueue != nullptr &&
           s.lastWriteQueue->GetCompletedValue() >= s.lastWriteValue;
}
```

**不变量：**

1. AS 在任何 GPU 读取（`DispatchRays`、TLAS 构建、着色器 ray query）前必须存在前置构建且依赖已建立（同队列命令顺序/屏障或跨队列 `waitTokens`）；CPU 侧查询压缩尺寸（`GetAccelerationStructureCompactedSize`）或回收源 AS 前必须满足 `IsBuildCompleteOnCpu`（对应队列已完成至 `lastWriteValue`）。
2. 同一 AS 上不得并发提交 `Build`/`Update`；按命令顺序串行，后者不得早于前者完成。
3. `Update` 不得改变几何类型、几何数量、各几何图元数及 TLAS 的 `instanceCount`（须与上次 `Build` 或 `Clone` 继承的结构一致；隐藏实例须将 mask 或 BLAS 地址置 0）；TLAS 的实例数不得超过创建时的 `maxInstanceCount`，实例缓冲内容可在两次更新之间变化。
4. `Compact` 的源 `src` 必须以 `allowCompaction=true` 创建并已构建；`dst` 以 `explicitSize = GetAccelerationStructureCompactedSize(src)` 且 `compactSource = src` 创建（`allowCompaction=false`、`allowUpdate=false`）。压缩完成前源 AS 保持有效，压缩完成后才能复用/销毁。
5. 输入缓冲（顶点/索引/AABB/实例）在对应构建完成前不得被写入；Debug 层按录制期的用途记录告警。
6. scratch 由内部池按 token 回收；池不得复用仍被 GPU 使用的 scratch，也不得因预算不足静默改为同步分配。

**失败模式：**

| 场景 | 返回 | 说明 |
| --- | --- | --- |
| 未构建即 dispatch / TLAS 引用 | `ValidationFailed` | Debug 层拦截；Release 未定义 |
| `Update` 改变几何类型/数量/图元数或 TLAS 实例数 | `InvalidArgument` | 创建及 `Build` 时记录几何与实例数约束 |
| `Update` 用于未 `Build` 的 AS | `InvalidState` | 必须先 `Build` |
| 实例数超 `maxInstanceCount` | `InvalidArgument` | 构建期校验 |
| 飞行中 `Destroy` AS | 延迟回收 | 按各队列水位，不提前释放 |
| scratch 预算不足 | `OutOfMemory` | 不得降级为同步分配 |

**验证：** T-26；Null 后端模拟 `initialBuildValue`/`lastWriteValue` 水位；注入“缺少前置构建或跨队列 `waitTokens` 依赖即引用”与“构建未在 CPU 完成即查询压缩尺寸”的负例。

### 4.19 SBT 布局计算与访问校验

```cpp
struct SbtLayout {
    uint64_t regionOffset[4];  // RayGen/Miss/Hit/Callable
    uint32_t recordStride[4];
    uint64_t totalBytes;       // 64 位累加，禁止用 32 位截断
};

SbtLayout ComputeSbtLayout(const ShaderBindingTableDesc& d, uint32_t handleSize) {
    const uint32_t align = 64;  // RHI 取后端要求与 64 的较大值
    SbtLayout l{};
    uint64_t offset = 0;
    const uint32_t counts[4] = {d.rayGenRecords, d.missRecords, d.hitRecords, d.callableRecords};
    for (int i = 0; i < 4; ++i) {
        const uint64_t rawStride = static_cast<uint64_t>(handleSize) + d.maxLocalDataSize;
        const uint64_t stride64 = (rawStride + align - 1) / align * align; // 64 位对齐防溢出，并校验 <= 后端最大步长（如 4096B）
        l.regionOffset[i] = offset;
        l.recordStride[i] = static_cast<uint32_t>(stride64);
        offset += stride64 * counts[i];  // 64 位乘加，写入前校验上限
    }
    l.totalBytes = offset;
    return l;
}
```

**不变量：**

1. 区域偏移单调递增且互不重叠；每个区域起始偏移与步长均满足对齐。
2. 单条记录步长与总大小均用 64 位计算；单条记录步长超过后端上限（如 Vulkan `maxShaderGroupStride` / D3D12 4096 字节）或总大小超过后端上限时返回 `Unsupported`，分配失败返回 `OutOfMemory`，不得回绕。总记录数超过 `Caps.maxSbtRecords`（`kUnlimited` 表示无独立限制）返回 `Unsupported`。
3. 记录写入必须是"区域内索引 < 该区域记录数"，否则 `InvalidArgument`；同一记录重复写入以最后一次为准（Debug 告警）。
4. `groupIndex` 必须指向 `RayTracingPipelineDesc.groups` 中的同类型组；RayGen 记录只能引用 RayGen 组，Hit 记录只能引用 Hit 组，以此类推。
5. dispatch 的起始索引与递归中的 SBT 记录偏移均须合法（记录数为 0 的 `Miss`/`Hit`/`Callable` 区域起始索引必须为 0，非空区域不得越过区域尾部）；Debug 层在录制期与提交期各校验一次。
6. `Build` 是单向门：之后任何 `WriteRecord` 返回 `InvalidState`；唯一例外是 `allowLocalDataUpdate=true` 时的 `UpdateLocalData`，且只能在 `readyAfter` 完成后进行，局部数据长度不得超过 `maxLocalDataSize`。
7. `UpdateLocalData` 不改变记录数与步长，不触发整表重建；渲染器可把它用于每帧 raygen 常量更新，从而在稳态帧保持"SBT 重建次数为 0"。

**失败模式：**

| 场景 | 返回 | 说明 |
| --- | --- | --- |
| 区域计数为 0 的 RayGen | `InvalidArgument` | 至少一条 raygen |
| 记录索引越界 | `InvalidArgument` | 含 `index >= count` |
| 组类型与区域不匹配 | `InvalidArgument` | 例如 Hit 记录引用 Miss 组 |
| `Build` 后写入完整记录 | `InvalidState` | 需新建 SBT；局部数据改用 `UpdateLocalData` |
| dispatch 偏移越过区域 | `InvalidArgument` | 录制期校验 |
| SBT 与管线不匹配 | `ValidationFailed` | SBT 记录编码依赖管线 |

**验证：** T-27；Null 后端按表驱动校验布局与越界分支。

### 4.20 光追/网格与自动屏障、队列的交互

自动模式下，AS 的构建与读取纳入 4.2 的全局状态表：

| 命令 | 资源 | `before → after` |
| --- | --- | --- |
| `BuildAccelerationStructure(Build)` | 目标 AS | `Undefined / AccelerationStructureRead / AccelerationStructureWrite → AccelerationStructureWrite`（原地重建须同步前序读/写） |
| `BuildAccelerationStructure(Update)` | 目标 AS | `AccelerationStructureRead / AccelerationStructureWrite → AccelerationStructureWrite`（源为自身） |
| TLAS 构建 | 队列内挂起的 BLAS 写（全局 AS 屏障） | `AccelerationStructureWrite → AccelerationStructureRead`（无法从 GPU `instanceBuffer` 枚举单颗 BLAS，发射全局/管线级 AS 内存屏障） |
| `DispatchRays` / 着色器 ray query | TLAS 及队列内挂起的 BLAS 写 | `AccelerationStructureWrite → AccelerationStructureRead`（对 TLAS 与队列内未同步的 AS 写发射管线级 AS 内存屏障） |
| `CopyAccelerationStructure(Clone/Compact)` | 源 AS | `AccelerationStructureWrite → AccelerationStructureRead` |
| `CopyAccelerationStructure` | 目标 AS | `Undefined / AccelerationStructureRead / AccelerationStructureWrite → AccelerationStructureWrite` |

**规则：**

1. 几何/实例输入缓冲在构建前必须处于 `ShaderRead`（仅声明 `BufferUsage::AccelerationStructureInput` 的缓冲亦允许转入该状态；`Caps.rayTracing=true || Caps.rayQuery=true` 时后端须在构建前屏障中覆盖 AS 构建管线阶段，如 Vulkan `VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR`）；TLAS 构建与 `DispatchRays`/ray query 间接引用的 BLAS 无法在提交期从 `GpuOnly` `instanceBuffer` 逐个枚举，因此自动模式在当前队列存在未同步的 `AccelerationStructureWrite` 时，于 TLAS 构建或光追分发前发射全局/管线级加速结构内存屏障（如 Vulkan `AS_BUILD_WRITE → AS_READ` 全局内存屏障 / D3D12 全局 UAV 屏障），并将队列内挂起的 BLAS 写状态统一推进为 `AccelerationStructureRead`。构建后不自动改回，需由后续用途驱动。
2. AS 构建与 `DispatchRays` 均在 `Graphics` 队列录制（见 5.3），同队列内由自动/手动屏障衔接；若 `Compute` 队列上的普通 `Dispatch` 通过 `rayQuery` 跨队列读取 AS，调用者必须通过 `waitTokens` 显式等待构建 token。
3. `DispatchRays` 在 RenderPass 外录制；网格 dispatch 可在 RenderPass 内录制，其附件状态由 `BeginRenderPass` 统一处理，不额外引入 AS 状态。
4. 手动屏障模式下，AS 的 `Undefined/Write/Read` 转换由调用者负责；RHI 只在 Debug 层校验，不插入任何隐藏屏障。
5. 同一录制内容与提交顺序必须产生相同的 AS/SBT 屏障序列，便于回放与对比（与 4.2 的确定性要求一致）。
6. AS 与 SBT 的延迟销毁沿用 4.1 的逐队列水位；`Destroy` 后其设备地址与缓冲立即不可再被新提交引用。

**失败模式：**

| 场景 | 现象 | 对策 |
| --- | --- | --- |
| 自动模式漏插 AS 状态转换 | 验证层报布局/访问错误 | 状态表覆盖 `AccelerationStructure*`；T-26/T-28 |
| 手动模式未转换 | 驱动校验失败或结果错误 | Debug 校验 + 文档约束 |
| 跨队列无 `waitTokens` | 读到未完成 AS | 提交期校验 + T-10/T-26 |
| RenderPass 内 dispatch rays | 后端校验失败 | 录制期 `ValidationFailed` |

**验证：** T-26～T-28；Debug 验证层 + Null 后端状态表断言。

---

## 5. 接口设计草案（C++ 风格伪代码）

### 5.0 适配器与设备创建

适配器选择与设备创建采用显式的三步流程：枚举 → 选择 → 创建。（`Caps` 定义见 5.1，此处为前置引用。）

```cpp
namespace rhi {

enum class BackendType : uint32_t { Auto, Vulkan, D3D12, Metal, Null };
enum class AdapterType : uint32_t { DiscreteGpu, IntegratedGpu, VirtualGpu, Software, Other };
// 自动屏障模式：Inherit 表示采用 DeviceDesc.enableAutomaticBarriersDefault
enum class AutomaticBarrierMode : uint32_t { Inherit, Enabled, Disabled };

struct AdapterInfo {
    uint32_t adapterIndex = 0;          // 仅在本进程 + 本后端内有效
    BackendType backend = BackendType::Null;
    AdapterType type = AdapterType::Other;
    const char* name = "";              // 指向后端静态存储，无需释放
    uint64_t dedicatedMemoryBytes = 0;  // 0 表示未知
    uint32_t apiVersion = 0;
    bool supportsPresent = false;       // 是否可创建 SwapChain
    Caps capsPreview;                   // 能力预览；运行时以 Device::GetCaps() 为准
};

struct DeviceDesc {
    BackendType backend = BackendType::Auto; // Auto 表示由平台层选择
    uint32_t adapterIndex = 0;
    uint32_t framesInFlight = 2;        // 必须满足 1 <= framesInFlight <= caps.maxFramesInFlight
    bool enableAutomaticBarriersDefault = true; // CommandListDesc 未显式设置时采用
    bool enableDebugLayer = false;      // Release 默认关闭；开启不改变合法路径行为
    bool enableStats = false;           // 对应 StatsSnapshot::enabled
    bool enablePresentation = false;    // 启用窗口呈现时置 true
    std::span<const QueueType> requestedQueues; // 为空表示只要 Graphics
    std::span<const char* const> requiredInstanceExtensions; // 呈现场合由窗口宿主提供
    const char* appName = "";
};

// out 为空时只写 outCount 并返回 Ok，供两段式查询；否则 outCount 为容量，不足返回 InvalidArgument
[[nodiscard]] Result EnumerateAdapters(BackendType, std::span<AdapterInfo> out, uint32_t* outCount);

// 成功后 out 拥有唯一 Device；失败时 out 保持 nullptr，不得部分构造
[[nodiscard]] Result CreateDevice(const DeviceDesc&, std::unique_ptr<Device>& out);

}
```

规则：

- `EnumerateAdapters` 的 `backend` 参数不接受 `BackendType::Auto`（返回 `InvalidArgument`）；`Auto` 只用于 `DeviceDesc`。
- `EnumerateAdapters` 无副作用、可并发调用；适配器顺序不保证稳定，`adapterIndex` 不得持久化到配置文件作为唯一标识（可配合 `name + apiVersion` 做启发式匹配）。
- `CreateDevice` 必须校验 `DeviceDesc` 与 `capsPreview` 的一致性；请求不支持的队列类型返回 `Unsupported`，而不是隐式降级。
- `requestedQueues` 中同一 `QueueType` 最多出现一次（`GetQueue(QueueType)` 每类型只返回一个队列），重复项返回 `InvalidArgument`；队列总数不得超过 `kMaxQueues`（见 4.1，当前版本 3 种 `QueueType` 去重后最多为 3，此处为未来扩展队列类型的预留校验），超出返回 `Unsupported`。
- 同一进程允许创建多个 Device（如编辑器分屏），但**同一适配器上的多 Device 共享显存**，由调用方负责预算。
- `backend` 必须与当前编译期启用的后端匹配；未编译的后端返回 `Unsupported`。
- `CreateDevice` 必须在返回前校验 `Caps` 完整性：`maxFramesInFlight >= 1`、全部六类对齐字段均 `>= 1`、`shaderLanguage != Unknown`、`maxTexture2DDimension/maxTextureArrayLayers/maxBufferSizeMB/maxBindingSets/maxBindingsPerSet/maxPushConstantSize/maxVertexBuffers/maxVertexInputStride/maxColorAttachments/maxFramebufferWidth/maxFramebufferHeight/maxStorageBufferRange/maxUniformBufferRange` 均 `> 0`、`computeShader=true` 时 `maxComputeWorkgroupSize[0..2]` 均 `> 0`、`supportedSampleCounts & 1 != 0`、`maxSamplerAnisotropy >= 1`、`maxDrawIndirectCount >= 1`，且能力位与关联容量一致（`bindless=true` 时 `maxBindingsPerSet >= 4`、`maxBindlessDescriptors > 0` 且 `maxBindlessSampledTextures/maxBindlessStorageTextures/maxBindlessSamplers/maxBindlessBuffers` 至少一项 `> 0`，`bindlessUpdateAfterBind||bindlessPartiallyBound` 为 true 时 `bindless` 必须为 true；`rayTracing=true` 时 `bufferDeviceAddress=true` 且 `maxRayRecursionDepth>=1`；`rayQuery=true` 时 `bufferDeviceAddress=true`；`rayTracingUpdate||rayTracingCompaction` 为 true 时 `rayTracing || rayQuery` 必须为 true；`rayTracingIndirect=true` 时 `rayTracing` 必须为 true；`meshShader=true` 时 `maxMeshOutputVertices>=1`、`maxMeshOutputPrimitives>=1` 且 `maxMeshWorkgroupSize[0..2]>0`；`taskShader||meshShaderIndirect` 为 true 时 `meshShader` 必须为 true；`timestampQuery||occlusionQuery||pipelineStatisticsQuery` 为 true 时 `maxQueriesPerPool>0`，且 `timestampQuery` 还要求 `timestampFrequencyHz>0`，`timestampAtBlit=true` 要求 `timestampQuery=true && copyQueue=true`）。任一不满足视为后端实现缺陷，返回 `InvalidState`（见 C-45）。`maxTexture3DDimension` 允许为 `0`（表示不支持 3D 纹理）；大于 `0` 时必须按 5.10 校验 3D 纹理尺寸。
- `CommandList` 的自动屏障采用三态：`CommandListDesc.automaticBarriers == Inherit` 时取 `DeviceDesc.enableAutomaticBarriersDefault`；显式 `Enabled`/`Disabled` 优先，不受 Device 默认影响。
- `CreateDevice` 必须校验 `DeviceDesc.framesInFlight`：为 0 时返回 `InvalidArgument`，大于 `capsPreview.maxFramesInFlight` 时返回 `Unsupported`，不得静默截断（否则帧槽数组越界）。
- `CreateDevice` 失败不得留下部分初始化的全局状态（如已创建的实例/工厂），由后端在返回前回滚。
- `Device::Shutdown` 是幂等的：重复调用返回 `Ok`；首次调用成功后仅 `Shutdown()`（重复调用）、`IsLost()`、`GetLastError()`、`GetId()`、`GetCaps()`、`GetAdapterInfo()` 可安全调用（`IsTokenComplete` 返回 `false`），其余返回 `Result` 的接口返回 `InvalidState`，返回指针或值快照的查询接口返回 `nullptr` 或默认值。

### 5.1 基础类型

```cpp
namespace rhi {

// 容量哨兵：用于 Caps 中"无额外限制"的字段；0 一律表示不支持或后端未填充
constexpr uint32_t kUnlimited = 0xFFFFFFFFu;

enum class ErrorCode : uint32_t {
    Ok = 0,
    InvalidArgument,      // 描述不合法、必填字段缺失、尺寸越界
    InvalidHandle,        // index == 0 或槽位从未分配
    StaleHandle,          // 代际不匹配（已销毁或槽位被复用）
    ForeignHandle,        // 句柄属于其他 Device
    InvalidState,         // 状态机不允许当前操作（如未 End 就 Submit）
    OutOfMemory,
    Unsupported,          // 当前后端或 Caps 不支持
    DeviceLost,
    ValidationFailed,     // 契约违规、布局不匹配、Debug 层拦截
    NotReady,             // 资源尚不可用（回读未完成、上传未提交）
    Timeout,
    ShaderCompileFailed,
    AlreadyInUse,         // 对象被占用（如 CommandList 仍在录制中）
    SwapChainOutOfDate,   // 交换链失效（窗口尺寸/表面变化），需 Resize 后重建
    InternalError,        // 后端内部不可恢复错误；与 DeviceLost 同属致命错误
};

struct Result {
    ErrorCode code = ErrorCode::Ok;
    std::string message;  // 仅在错误路径分配；成功时为空

    bool ok() const { return code == ErrorCode::Ok; }
    explicit operator bool() const { return ok(); }

    static Result Success() { return {}; }
    static Result Failure(ErrorCode c, std::string msg = {}) {
        return Result{c, std::move(msg)};
    }
};

enum class QueueType : uint32_t { Graphics, Compute, Copy };

// 单阶段标识：用于 ShaderDesc::stage 等"只允许一个阶段"的场景
enum class ShaderStage : uint32_t {
    Vertex = 0, Fragment = 1, Compute = 2,
    // 扩展管线阶段
    RayGen = 3, Miss = 4, ClosestHit = 5, AnyHit = 6, Intersection = 7, Callable = 8,
    Task = 9, Mesh = 10,
};

// 位掩码：用于绑定可见性等"可组合"场景；禁止与 ShaderStage 互相赋值
enum class ShaderStageFlags : uint32_t {
    None     = 0,
    Vertex   = 1u << 0,
    Fragment = 1u << 1,
    Compute  = 1u << 2,
    RayGen   = 1u << 3,
    Miss     = 1u << 4,
    ClosestHit = 1u << 5,
    AnyHit   = 1u << 6,
    Intersection = 1u << 7,
    Callable = 1u << 8,
    Task     = 1u << 9,
    Mesh     = 1u << 10,
    AllGraphics = (1u << 0) | (1u << 1) | (1u << 9) | (1u << 10),
    AllRayTracing = (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8),
};

// 后端期望的字节码格式；Unknown 表示后端未填充，CreateDevice 视为 Caps 不完整
enum class ShaderLanguage : uint32_t { Unknown = 0, SPIRV, DXIL, MSL };

// 位标志：能力查询与用途声明统一使用该风格
enum class FormatSupport : uint32_t {
    None            = 0,
    Sampled         = 1u << 0,
    Storage         = 1u << 1,
    ColorAttachment = 1u << 2,
    DepthStencil    = 1u << 3,
    CopySrc         = 1u << 4,
    CopyDst         = 1u << 5,
};

constexpr FormatSupport operator|(FormatSupport a, FormatSupport b) {
    return static_cast<FormatSupport>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}
constexpr bool Has(FormatSupport set, FormatSupport need) {
    return (static_cast<uint32_t>(set) & static_cast<uint32_t>(need)) == static_cast<uint32_t>(need);
}

enum class Format : uint16_t {
    Undefined,
    R8Unorm, R8Snorm, R8Uint, R8Sint,
    R16Unorm, R16Float, R16Uint, R16Sint,
    R32Float, R32Uint, R32Sint,
    RG8Unorm, RG16Float, RG32Float,
    RGB32Float, RGB32Uint, RGB32Sint,  // 常用 3 分量顶点属性格式
    RGBA8Unorm, RGBA8UnormSrgb, RGBA8Uint, RGBA8Sint,
    BGRA8Unorm, BGRA8UnormSrgb,
    RGBA16Float, RGBA32Float,
    R11G11B10Float,
    D16Unorm, D24UnormS8Uint, D32Float, D32FloatS8Uint,
    // 压缩格式（BC/ASTC/ETC2；使用前必须 QueryFormatSupport）
    BC1Unorm, BC3Unorm, BC4Unorm, BC5Unorm, BC6HUFloat, BC7Unorm,
    ASTC4x4Unorm, ASTC6x6Unorm, ASTC8x8Unorm,
    ETC2RGB8Unorm, ETC2RGBA8Unorm, EACR11Unorm, EACRG11Unorm,
};

enum class IndexFormat : uint32_t { UInt16, UInt32 };

struct Extent2D { uint32_t width = 0; uint32_t height = 0; };
struct Extent3D { uint32_t width = 0; uint32_t height = 0; uint32_t depth = 1; };
struct Offset3D { int32_t x = 0; int32_t y = 0; int32_t z = 0; };

// 格式的物理信息；由 Device::GetFormatInfo 查询，用于上传/拷贝/视图的合法性与尺寸计算
struct FormatInfo {
    uint32_t bytesPerBlock = 0;        // 压缩格式为块字节数，非压缩为纹素字节数
    Extent2D blockExtent{1, 1};        // 压缩块尺寸；非压缩为 1x1
    bool compressed = false;
    bool depth = false;
    bool stencil = false;
    bool srgb = false;
};

struct Rect { int32_t x = 0; int32_t y = 0; uint32_t width = 0; uint32_t height = 0; };
struct Viewport { float x = 0; float y = 0; float width = 0; float height = 0;
                  float minDepth = 0.0f; float maxDepth = 1.0f; };

struct Color { float r = 0, g = 0, b = 0, a = 0; };
struct ClearValue {
    enum class Kind : uint32_t { Color, DepthStencil } kind = Kind::Color;
    Color color;            // Kind::Color
    float depth = 1.0f;     // Kind::DepthStencil
    uint8_t stencil = 0;    // Kind::DepthStencil
};

enum class BufferUsage : uint32_t {
    None        = 0,
    Vertex      = 1u << 0,
    Index       = 1u << 1,
    Uniform     = 1u << 2,
    Storage     = 1u << 3,
    Indirect    = 1u << 4,
    CopySrc     = 1u << 5,
    CopyDst     = 1u << 6,
    // 光追几何/实例输入（顶点、索引、AABB、实例缓冲）
    AccelerationStructureInput = 1u << 7,
    // 允许 GetBufferInfo 返回稳定的 GPU 虚拟地址（供光追/Debug/外部互操作）
    DeviceAddress = 1u << 8,
};

enum class TextureUsage : uint32_t {
    None            = 0,
    Sampled         = 1u << 0,
    Storage         = 1u << 1,
    ColorAttachment = 1u << 2,
    DepthStencil    = 1u << 3,
    CopySrc         = 1u << 4,
    CopyDst         = 1u << 5,
    Present         = 1u << 6,
};

enum class TextureType : uint32_t { Texture1D, Texture2D, Texture3D, Cube };
// 纹理视图维度类型，允许与源 TextureType 不同（如 2D 数组视图、CubeArray 视图）
enum class TextureViewType : uint32_t {
    Texture1D, Texture1DArray, Texture2D, Texture2DArray, Texture3D, Cube, CubeArray,
};

// 深度/模板平面；非深度模板格式只能为 All
enum class TextureAspect : uint32_t { All, DepthOnly, StencilOnly };

enum class MemoryType : uint32_t {
    GpuOnly,    // 设备本地；不可映射
    Upload,     // CPU 可见、GPU 读；用于上传暂存
    Readback,   // CPU 可见、GPU 写；用于回读
};

enum class ResourceState : uint32_t {
    Undefined,
    Common,
    VertexBuffer,
    IndexBuffer,
    ConstantBuffer,
    ShaderRead,
    StorageRead,
    StorageWrite,
    StorageReadWrite,            // 读写同一 SSBO/存储纹理（原子计数、原地累加）
    RenderTarget,
    DepthRead,
    DepthWrite,
    DepthReadWrite,              // 深度测试 + 深度写入同时启用
    ResolveSrc,
    ResolveDst,
    CopySrc,
    CopyDst,
    IndirectArgument,
    // 光追加速结构
    AccelerationStructureWrite,  // BLAS/TLAS 构建或更新写入
    AccelerationStructureRead,   // TLAS 构建读取 BLAS、dispatch 中读取 TLAS/BLAS
    Present,
};

// 跨队列共享声明；当前版本的自动屏障只在同队列内保证顺序
enum class SharingMode : uint32_t { Exclusive, Concurrent };

struct Caps {
    uint32_t apiVersion = 0;
    const char* backendName = "";
    ShaderLanguage shaderLanguage = ShaderLanguage::Unknown; // 后端期望的字节码格式；Unknown 视为未填充

    // 功能位（默认 false 表示"未填充/不支持"；后端必须显式赋值，CreateDevice 校验完整性）
    bool computeShader = false;
    bool bindless = false;
    bool bindlessUpdateAfterBind = false;  // 已提交引用后是否仍允许更新描述符
    bool bindlessPartiallyBound = false;   // 是否允许未写入的槽位参与渲染而不报错
    bool dynamicRendering = false;
    // 扩展管线
    bool bufferDeviceAddress = false;     // 支持 BufferUsage::DeviceAddress 与 GetBufferInfo().deviceAddress；rayTracing=true 或 rayQuery=true 时必须为 true
    bool rayTracing = false;              // 完整光追管线（AS 构建 + RayTracingPipeline / SBT / DispatchRays）
    bool rayTracingUpdate = false;        // 支持 AS Update 模式（否则只能整体重建；要求 rayTracing || rayQuery）
    bool rayTracingCompaction = false;    // 支持 AS Compact 拷贝以缩小占用（要求 rayTracing || rayQuery）
    bool rayTracingIndirect = false;      // 支持 DispatchRaysIndirect（要求 rayTracing）
    bool rayQuery = false;                // 支持 AS 构建 + Compute 阶段 ray query（可独立于 rayTracing 启用，适配移动 GPU，见 Q-165）
    bool meshShader = false;              // 支持 Mesh 阶段
    bool meshShaderIndirect = false;      // 支持 DispatchMeshIndirect
    bool taskShader = false;              // 支持 Task（amplification）阶段；要求 meshShader
    bool timelineFence = false;           // 信息性标志：标识底层是否原生支持时间线同步；false 时由 RHI 内部模拟，不影响接口语义
    bool indirectDraw = false;
    bool multiDrawIndirectCount = false;  // 支持 DrawIndexedIndirectCount（Vulkan 1.2 Core / VK_KHR_draw_indirect_count，闭合 RA-R-02）
    bool indirectDispatch = false;
    bool timestampQuery = false;
    bool occlusionQuery = false;
    bool pipelineStatisticsQuery = false;
    bool asyncPipelineCompile = false;      // 可由 RHI 线程池模拟；false 表示只能同步编译
    bool pipelineCachePersistence = false; // 是否支持导出/导入缓存 blob
    bool copyQueue = false;
    bool computeQueue = false;
    bool poolBindingSets = false;   // 绑定集是否可池化复用
    bool memoryAliasing = false;   // 是否支持内存别名；TransientResourcePool 的前置条件
    bool msaaResolve = false;      // 是否支持 EndRenderPass 隐式解析；false 时只能走 ResolveTexture
    bool depthResolve = false;     // 是否支持深度/模板解析
    bool timestampAtBlit = false;  // 是否允许在 Copy 队列写时间戳
    bool wireframe = false;        // 是否支持 PolygonMode::Line
    bool pointFillMode = false;    // 是否支持 PolygonMode::Point（D3D12/Metal 不支持）
    bool wideLines = false;        // 是否支持 RasterizerState::lineWidth != 1.0f（D3D12/Metal 不支持）
    bool vertexAttributeDivisor = false; // 是否支持 VertexBinding::instanceStepRate != 1
    bool depthClamp = false;       // 是否支持 depthClampEnable
    bool customBorderColor = false; // 是否支持任意浮点边界色；false 时只允许 TransparentBlack/OpaqueBlack/OpaqueWhite

    // 上限（0 = 不支持或未填充；kUnlimited = 无额外限制）
    uint32_t maxTexture2DDimension = 0;
    uint32_t maxTexture3DDimension = 0;
    uint32_t maxTextureArrayLayers = 0;
    uint32_t maxBufferSizeMB = 0;
    uint32_t maxStorageBufferRange = 0;    // 单次 SSBO/UAV 可见范围上限
    uint32_t maxUniformBufferRange = 0;    // 单次 UBO/CBV 可见范围上限
    uint32_t maxFramebufferWidth = 0;
    uint32_t maxFramebufferHeight = 0;
    uint32_t maxVertexInputStride = 0;
    uint32_t maxBindingSets = 0;
    uint32_t maxBindingsPerSet = 0;        // 默认 0 以纳入 CreateDevice 完整性校验
    uint32_t maxPushConstantSize = 0;
    uint32_t maxVertexBuffers = 0;
    uint32_t maxColorAttachments = 0;      // 默认 0 以纳入 CreateDevice 完整性校验
    uint32_t supportedSampleCounts = 1;    // 位掩码：bit0=1x、bit1=2x、bit2=4x、bit3=8x；bit0 必须置位
    uint32_t maxComputeWorkgroupSize[3] = {0, 0, 0};
    uint32_t maxFramesInFlight = 0;
    uint64_t timestampFrequencyHz = 0;     // 0 表示时间戳不可用
    uint32_t maxQueriesPerPool = 0;
    uint32_t maxBindlessDescriptors = 0;   // 0 表示不支持 bindless；本项及以下四项均报告扣除保留 slot=0 后的最大可用容量
    uint32_t maxBindlessSampledTextures = 0;
    uint32_t maxBindlessStorageTextures = 0;
    uint32_t maxBindlessSamplers = 0;
    uint32_t maxBindlessBuffers = 0;
    uint32_t maxSamplerAnisotropy = 1;     // 1 表示不支持各向异性
    uint32_t maxDrawIndirectCount = 1;     // 间接绘制批最大条数；1 表示仅单条
    // 光追与网格着色上限（rayTracing=false / meshShader=false 时这些值无意义）
    uint32_t maxRayRecursionDepth = 0;
    uint32_t maxRayDispatchInvocations = kUnlimited; // 单次 DispatchRays 的最大总调用数；kUnlimited 表示 RHI 不额外限制（仍受后端单维最大尺寸约束）
    uint32_t maxRayPayloadSize = kUnlimited;         // kUnlimited 表示无额外 RHI 限制（仍受后端约束）
    uint32_t maxRayAttributeSize = kUnlimited;       // kUnlimited 表示无额外 RHI 限制
    uint32_t maxSbtRecords = kUnlimited;             // 单个 SBT 总记录数上限；kUnlimited 表示无独立限制
    uint32_t maxMeshOutputVertices = 0;
    uint32_t maxMeshOutputPrimitives = 0;
    uint32_t maxMeshWorkgroupSize[3] = {0, 0, 0}; // 逐分量上限；meshShader=false 时为 0，开启时必须填实际值

    // 对齐：0 表示后端未填充（CreateDevice 失败）；调用者按这些值校验合法性（单位字节）
    uint32_t minUniformBufferOffsetAlignment = 0;
    uint32_t minStorageBufferOffsetAlignment = 0;
    uint32_t minBufferCopyOffsetAlignment = 0;       // 直接 GPU 缓冲↔纹理拷贝/回读偏移硬性下限（D3D12 为 512，Vulkan/Metal 须 >= 4 以满足深度/模板 4 字节偏移约束）
    uint32_t minBufferCopyRowPitchAlignment = 0;     // 直接 GPU 缓冲↔纹理拷贝/回读行跨距硬性下限（D3D12 为 256，Vulkan/Metal 可为 1 或块字节数）
    uint32_t optimalBufferCopyOffsetAlignment = 0;   // 仅性能建议，不作为合法性硬校验
    uint32_t optimalBufferCopyRowPitchAlignment = 0; // 仅性能建议，不作为合法性硬校验
};

} // namespace rhi
```

说明：

- `Caps` 是 Device 创建时填充的不可变快照，`GetCaps()` 返回常量引用；能力变化（设备丢失重建）以新 Device 表达。
- **哨兵约定**：容量字段 `0` 表示"不支持/未填充"，`kUnlimited` 表示"无额外限制"；能力位默认 `false` 也代表"未填充/不支持"。后端必须显式填充所有影响创建校验的字段，`CreateDevice` 对缺失项返回 `InvalidState`（C-45）。
- `shaderLanguage` 为必填：渲染器按该值提供 SPIR-V/DXIL/MSL 字节码，`ShaderDesc.language` 与之不一致时 `CreateShader` 返回 `Unsupported`。RHI 不做跨语言转换（见 1.2）。
- `Format` 的压缩与深度补充说明见附录 D；所有压缩/深度格式在使用前必须通过 `QueryFormatSupport` 校验；块尺寸、纹素/块字节数统一通过 `GetFormatInfo` 查询（见 5.2、附录 D）。
- 位标志类型（`FormatSupport`、`BufferUsage`、`TextureUsage`、`ShaderStageFlags`）统一按位使用并需提供 `operator|`（文中仅展示 `FormatSupport` 的实现）；禁止直接对位标志做 `==` 比较。`ShaderStage` 是单值枚举，不得按位组合。
- **对齐字段分两类**：`min*Alignment`（含 `minBufferCopyOffsetAlignment`/`minBufferCopyRowPitchAlignment`）是硬性下限（不满足返回 `InvalidArgument`）；`optimal*Alignment` 只是性能建议，禁止作为合法性硬校验。纯缓冲区拷贝的硬性要求为 4 字节倍数；直接 GPU 缓冲↔纹理拷贝与回读须同时满足 `minBufferCopy*Alignment` 与纹素块字节数对齐；`UploadManager::UploadTexture`（CPU 侧拷贝进内部暂存）仅要求按纹素块字节数对齐（C-51）。
- 光追与网格着色由 Caps 显式开关：加速结构（AS 创建/构建/拷贝与 `BufferUsage::AccelerationStructureInput`）由 `rayTracing || rayQuery` 门控，`RayTracingPipeline`/SBT/`DispatchRays` 由 `rayTracing` 独立门控（未开启时返回 `Unsupported`）；`meshShader=false` 时含 Mesh/Task 阶段的管线返回 `Unsupported`。`taskShader` 仅在 `meshShader=true` 时有效。

创建类接口统一标记 `[[nodiscard]]`。致命错误进入 Device 错误状态，后续创建/提交快速失败，并可通过 Debug 接口取诊断。

### 5.2 Device

```cpp
struct SwapChainDesc;            // 定义见 5.9
class SwapChain;                 // 定义见 5.9；由后端通过 Device::CreateSwapChain 创建并持有
struct NativeTextureImportDesc;  // 定义见 5.11；WrapNativeTexture 的导入描述

// 资源句柄的只读信息快照；desc 中的 span 字段不在信息结构中保留
struct BufferInfo {
    uint64_t size = 0;
    BufferUsage usage = BufferUsage::None;
    MemoryType memory = MemoryType::GpuOnly;
    uint32_t structuredStride = 0;
    uint64_t deviceAddress = 0;   // 不支持 device address 时为 0
};
struct TextureInfo {
    Format format = Format::Undefined;
    TextureType type = TextureType::Texture2D;
    Extent3D extent{};
    uint32_t mipLevels = 1;
    uint32_t arrayLayers = 1;
    uint32_t sampleCount = 1;
    TextureUsage usage = TextureUsage::None;
};

class Device {
public:
    virtual ~Device() = default;

    virtual DeviceId GetId() const = 0;
    virtual const Caps& GetCaps() const = 0;
    virtual FormatSupport QueryFormatSupport(Format) const = 0;
    // 返回格式本身的静态物理布局信息（与当前 GPU 是否支持该纹理用途 QueryFormatSupport 无关，确保 RGB32* 等顶点专用格式可查询）；
    // 仅对 Format::Undefined、非法枚举值或非深度模板格式传非 All 平面时返回默认构造值（bytesPerBlock == 0）；
    // 组合深度/模板格式传 DepthOnly/StencilOnly 时返回对应单平面的纹素字节数（D24UnormS8Uint/D32FloatS8Uint 的 DepthOnly 均为 4B、StencilOnly 均为 1B），传 All 时 depth/stencil 为 true 但 bytesPerBlock == 0
    virtual FormatInfo GetFormatInfo(Format, TextureAspect aspect = TextureAspect::All) const = 0;
    virtual const ShaderReflection* GetReflection(Handle<Shader>) const = 0; // 句柄无效返回 nullptr
    virtual bool IsLost() const = 0;              // 设备丢失后创建/提交/查询快速失败（释放路径除外）
    virtual Result GetLastError() const = 0;      // 进入致命状态时的首个致命错误诊断；无错误返回 Ok（按值返回，避免并发失效）
    virtual const AdapterInfo& GetAdapterInfo() const = 0; // 创建时快照；Shutdown 后仍可查询
    virtual bool IsTokenComplete(const SubmissionToken&) const = 0; // token 值语义完成性查询；Shutdown 后返回 false
    // 按 token 阻塞等待（纳秒超时，UINT64_MAX 表示无限）；替代持有裸 Fence* 的等待方式
    [[nodiscard]] virtual Result WaitForToken(const SubmissionToken&, uint64_t timeoutNs) = 0;

    [[nodiscard]] virtual Result CreateBuffer(const BufferDesc&, Handle<Buffer>& out) = 0;
    [[nodiscard]] virtual Result CreateBufferView(const BufferViewDesc&, Handle<BufferView>& out) = 0;
    [[nodiscard]] virtual Result CreateTexture(const TextureDesc&, Handle<Texture>& out) = 0;
    [[nodiscard]] virtual Result CreateTextureView(const TextureViewDesc&, Handle<TextureView>& out) = 0;
    virtual BufferInfo GetBufferInfo(Handle<Buffer>) const = 0;    // 无效句柄返回零值
    virtual TextureInfo GetTextureInfo(Handle<Texture>) const = 0;  // 无效句柄返回 format == Undefined 且 extent.width/height == 0 的默认值
    // 仅允许 MemoryType::Upload 缓冲；返回 CPU 可写指针，调用者须保证写入区间不被在飞 GPU 提交读取
    [[nodiscard]] virtual Result MapBuffer(Handle<Buffer>, void** outMapped) = 0;
    virtual void UnmapBuffer(Handle<Buffer>) = 0;
    [[nodiscard]] virtual Result CreateSampler(const SamplerDesc&, Handle<Sampler>& out) = 0;
    [[nodiscard]] virtual Result CreateShader(const ShaderDesc&, Handle<Shader>& out) = 0;
    [[nodiscard]] virtual Result CreatePipelineLayout(const PipelineLayoutDesc&, Handle<PipelineLayout>&) = 0;
    [[nodiscard]] virtual Result CreateBindingLayout(const BindingLayoutDesc&, Handle<BindingLayout>&) = 0;
    [[nodiscard]] virtual Result CreatePipeline(const PipelineDesc&, Handle<Pipeline>& out) = 0;
    // 异步编译：返回时句柄可能处于 Compiling；失败通过状态与 DebugLayer 诊断体现
    [[nodiscard]] virtual Result CreatePipelineAsync(const PipelineDesc&, Handle<Pipeline>& out) = 0;
    virtual PipelineStatus GetPipelineStatus(Handle<Pipeline>) const = 0;      // 无效句柄返回 Invalid
    [[nodiscard]] virtual Result WaitPipelineReady(Handle<Pipeline>, uint64_t timeoutNs) = 0;
    [[nodiscard]] virtual Result CreateBindingSet(const BindingSetDesc&, Handle<BindingSet>& out) = 0;
    [[nodiscard]] virtual Result CreateQueryPool(const QueryPoolDesc&, Handle<QueryPool>& out) = 0;
    [[nodiscard]] virtual Result CreateCommandList(const CommandListDesc&, Handle<CommandList>& out) = 0;
    // 绑定集与瞬态池
    [[nodiscard]] virtual Result CreateBindlessHeap(const BindlessHeapDesc&, Handle<BindlessHeap>& out) = 0;
    [[nodiscard]] virtual Result CreateTransientPool(const TransientPoolDesc&, Handle<TransientResourcePool>& out) = 0;
    // 扩展管线
    [[nodiscard]] virtual Result CreateAccelerationStructure(const AccelerationStructureDesc&,
                                                             Handle<AccelerationStructure>& out) = 0;
    [[nodiscard]] virtual Result CreateRayTracingPipeline(const RayTracingPipelineDesc&,
                                                          Handle<RayTracingPipeline>& out) = 0;
    [[nodiscard]] virtual Result CreateShaderBindingTable(const ShaderBindingTableDesc&,
                                                          Handle<ShaderBindingTable>& out) = 0;
    // 由后端创建并注册 SwapChain，所有权归 Device；平台层仅通过 SwapChainDesc::nativeSurface 传入表面句柄
    [[nodiscard]] virtual Result CreateSwapChain(const SwapChainDesc&, Handle<SwapChain>& out) = 0;
    // 查询 AS 构建所需尺寸；scratch 由 RHI 内部池按此预留，用于容量规划与观测
    [[nodiscard]] virtual Result GetAccelerationStructureBuildSizes(
        const AccelerationStructureDesc&, AccelerationStructureBuildFlags flags,
        AccelerationStructureBuildSizes* out) const = 0;
    // 源 AS 已构建且 allowCompaction=true 时返回压缩后所需字节数；
    // 未构建返回 NotReady，allowCompaction=false 返回 Unsupported
    [[nodiscard]] virtual Result GetAccelerationStructureCompactedSize(
        Handle<AccelerationStructure> src, uint64_t* out) const = 0;

    // 查询结果：timeoutNs==0 为非阻塞轮询（以 QueryResult::available 标记就绪）；
    // timeoutNs>0 为最长等待时间，超时返回 Timeout；禁止传 UINT64_MAX
    [[nodiscard]] virtual Result GetQueryResults(Handle<QueryPool>, uint32_t first,
                                                 std::span<QueryResult> out,
                                                 uint64_t timeoutNs = 0) = 0;

    // 统计快照：只读、非阻塞；ResetStats 只用于基准/测试分段
    virtual StatsSnapshot GetStats() const = 0;
    virtual void ResetStats() = 0;

    // 管线缓存持久化：blob 与后端/驱动/设备绑定，禁止跨后端或跨版本复用
    [[nodiscard]] virtual Result GetPipelineCacheBlob(std::vector<std::byte>& out) const = 0;
    [[nodiscard]] virtual Result SetPipelineCacheBlob(std::span<const std::byte>) = 0;

    virtual Queue* GetQueue(QueueType) = 0;
    virtual CommandList* GetCommandList(Handle<CommandList>) = 0;
    virtual UploadManager* GetUploadManager() = 0;
    virtual ReadbackManager* GetReadbackManager() = 0;
    virtual DebugLayer* GetDebugLayer() = 0;
    virtual BindlessHeap* GetBindlessHeap(Handle<BindlessHeap>) = 0;               // 无效句柄返回 nullptr
    virtual TransientResourcePool* GetTransientPool(Handle<TransientResourcePool>) = 0;
    virtual RayTracingPipeline* GetRayTracingPipeline(Handle<RayTracingPipeline>) = 0; // 无效句柄返回 nullptr
    virtual ShaderBindingTable* GetShaderBindingTable(Handle<ShaderBindingTable>) = 0;
    virtual AccelerationStructure* GetAccelerationStructure(Handle<AccelerationStructure>) = 0; // 无效句柄返回 nullptr
    virtual SwapChain* GetSwapChain(Handle<SwapChain>) = 0;   // 无效句柄返回 nullptr

    // 延迟销毁：记录销毁时刻各队列已提交水位，GPU 完成后回收
    // 返回 Result 仅用于诊断（InvalidHandle/StaleHandle/ForeignHandle），调用者可忽略
    virtual Result Destroy(Handle<Buffer>) = 0;
    virtual Result Destroy(Handle<BufferView>) = 0;
    virtual Result Destroy(Handle<Texture>) = 0;
    virtual Result Destroy(Handle<TextureView>) = 0;
    virtual Result Destroy(Handle<Sampler>) = 0;
    virtual Result Destroy(Handle<Shader>) = 0;
    virtual Result Destroy(Handle<PipelineLayout>) = 0;
    virtual Result Destroy(Handle<BindingLayout>) = 0;
    virtual Result Destroy(Handle<Pipeline>) = 0;
    virtual Result Destroy(Handle<BindingSet>) = 0;
    virtual Result Destroy(Handle<QueryPool>) = 0;
    virtual Result Destroy(Handle<CommandList>) = 0;
    virtual Result Destroy(Handle<SwapChain>) = 0;   // 句柄来自 SwapChain::GetHandle()
    virtual Result Destroy(Handle<BindlessHeap>) = 0;
    virtual Result Destroy(Handle<TransientResourcePool>) = 0; // 若处于活动帧则先强制收尾（未闭合 pass 告警并闭合），未开帧时直接按水位延迟回收
    virtual Result Destroy(Handle<AccelerationStructure>) = 0;
    virtual Result Destroy(Handle<RayTracingPipeline>) = 0;
    virtual Result Destroy(Handle<ShaderBindingTable>) = 0;

    // 由 Device 在帧边界或提交回调中驱动；也可由渲染器主动调用
    virtual void CollectGarbage() = 0;

    // 退出路径：等待全部队列空闲后释放底层对象。仅用于初始化/关闭/重建，帧内禁用
    [[nodiscard]] virtual Result WaitIdle() = 0;
    // 幂等；重复调用返回 Ok；首次成功后除 Shutdown 自身、IsLost/GetLastError/GetId/GetCaps/GetAdapterInfo 与 IsTokenComplete（返回 false）外，返回 Result 的接口返回 InvalidState，返回指针/值快照的接口返回 nullptr/默认值
    [[nodiscard]] virtual Result Shutdown() = 0;

    // 受控后端特化；渲染器通用代码禁用（CI 白名单，见 2.3、5.11）
    virtual NativeHandle GetNativeHandle(NativeTypeTag) = 0;
    // 受控后端扩展查询；name 必须来自平台层白名单，禁止任意字符串泛化
    [[nodiscard]] virtual Result QueryExtension(const char* name, uint32_t version, void** out) = 0;
    // 导入平台层创建的原生纹理；所有权与同步由 desc 显式声明（见 5.11）
    [[nodiscard]] virtual Result WrapNativeTexture(const NativeTextureImportDesc&, Handle<Texture>& out) = 0;
};
```

**Destroy 协议：**

1. `Destroy(handle)` 不立即释放 GPU 资源。
2. 调用时对每个队列分别捕获 `lastSubmittedValue`，形成该资源在各队列上的回收目标（`target[q]`）。
3. 当**每个**相关队列都满足 `completedValue >= target[q]` 后（同队列内比较），资源进入回收池或真正释放；禁止跨队列比较数值。
4. 若资源从未提交使用，实现可在 `Destroy` 时跳过该资源的队列水位记录，或在 `CollectGarbage()` 中按“无引用”直接回收；若实现无法判定是否使用过，则按第 2 条的保守策略记录 `lastSubmittedValue`，回收可能推迟到这些提交完成，不得声称立即回收。
5. `CollectGarbage()` 可由帧边界、提交完成回调或渲染器主动调用；不得要求渲染器调用 `WaitIdle`。
6. 跨队列共享资源必须显式声明共享模式；当前版本自动屏障只保证同队列内。

**Device 级约束：**

- `Create*` 必须线程安全；返回失败时 `out` 保持 `{}`，不得部分构造。
- `MapBuffer` 仅允许 `MemoryType::Upload` 缓冲（`GpuOnly`/`Readback` 返回 `InvalidArgument`，回读统一经 `ReadbackManager::WaitFor`）；`outMapped` 为空返回 `InvalidArgument`，已映射缓冲重复调用返回 `AlreadyInUse`。支持按帧映射或持久映射，但调用者必须保证 CPU 写入区间不与仍在飞的 GPU 提交重叠（通常按帧槽隔离偏移或等待对应 `SubmissionToken` 完成）；后端须在 `UnmapBuffer` 时，以及缓冲处于持久映射状态下于 `Queue::Submit` 时，均保证 CPU 写入对 GPU 可见（或创建时仅选用 `HOST_COHERENT` 内存）。`UnmapBuffer` 对未映射缓冲、无效/非 Upload 句柄或 `Shutdown` 后调用为 no-op 并在 Debug 层告警；`Destroy(Handle<Buffer>)` 前须先 `UnmapBuffer`（未解除时 Debug 层告警并由 RHI 自动解除映射）。
- `GetQueue` 对不支持的队列类型返回 `nullptr`（由 `Caps.copyQueue/computeQueue` 提前告知），调用者必须判空。
- `Destroy` 对无效/过期句柄返回 `InvalidHandle`/`StaleHandle`，对瞬态池拥有的句柄返回 `ValidationFailed`（见 3.2）；Debug 层告警，不抛异常、不崩溃。
- `GetNativeHandle` 与 `GetLastError` 可在任意线程调用；`GetLastError` 按值返回，不存在指针被其他线程失效的问题。
- `IsTokenComplete` 对无效、已失效、SwapChain `imageReady` 凭据或 `Shutdown`/设备丢失后的 token 一律返回 `false`（不返回错误码）；`WaitForToken` 只接受本 Device 由 `Queue::Submit` 产生且仍有效的队列提交 token：无效、未签发或 SwapChain `imageReady` token 返回 `InvalidArgument`，超时返回 `Timeout`，设备丢失返回 `DeviceLost`，`Shutdown` 后返回 `InvalidState`。
- 致命错误集合固定为 `DeviceLost` 与 `InternalError`；`OutOfMemory`、`InvalidArgument`、`Unsupported` 等均为单次失败，不改变 Device 状态。进入致命状态后 `GetLastError()` 返回首个致命错误，除释放路径（`WaitIdle()`、`Shutdown()`、`Destroy()`）外，其余创建/提交/查询均快速失败并返回 `GetLastError().code`（其中 `IsLost()` 仅在 `DeviceLost` 时为 `true`，`InternalError` 需结合 `GetLastError()` 判定），直到 `Shutdown` 或设备重建。
- `CreatePipeline` 在存在相同描述且仍在 `Compiling` 的异步条目时必须等待其完成（语义上仍是同步接口）；等待上限由实现设定且必须有限，超时返回 `Timeout`，禁止无限阻塞渲染线程。
- `CreatePipelineAsync` 返回 `Ok` 仅表示编译任务已受理；句柄状态为 `Compiling`。编译失败时状态转为 `Failed`，句柄仍需 `Destroy`，错误通过 `DebugLayer` 输出（不进入仅记录致命错误的 `GetLastError`）。不得因重复描述创建第二份底层对象。
- `WaitPipelineReady` 对已处于 `Ready` 的句柄立即返回 `Ok`，编译最终失败（状态转为 `Failed`）时返回 `ShaderCompileFailed`，超时返回 `Timeout` 且不改变句柄状态，无效/过期句柄分别返回 `InvalidHandle`/`StaleHandle`，传入 `UINT64_MAX` 返回 `InvalidArgument`。禁止在渲染线程中长时间阻塞等待。
- `GetQueryResults` 只允许以有限 `timeoutNs` 调用：`timeoutNs == 0` 为非阻塞轮询，直接返回当前可用结果；`> 0` 为最长等待时间，超时返回 `Timeout`。传入 `UINT64_MAX` 返回 `InvalidArgument`；阻塞等待只允许在非渲染线程使用，渲染线程必须轮询并按 `QueryResult::available` 判断。
- `GetStats`/`ResetStats` 必须线程安全且不阻塞 GPU；`ResetStats` 在帧中途调用只影响后续计数，不回溯修改已返回快照。
- `Caps.pipelineCachePersistence == false` 时 `GetPipelineCacheBlob`/`SetPipelineCacheBlob` 返回 `Unsupported`。`GetPipelineCacheBlob` 返回的 blob 只保证在同一后端、同一驱动版本、同一设备上可复用；`SetPipelineCacheBlob` 对损坏数据必须返回 `InvalidArgument` 而非崩溃或静默忽略。
- 设备丢失后（`IsLost()==true`）：所有创建/提交/查询返回 `DeviceLost`，既有句柄不得再用于任何 GPU 操作；`GetQueryResults` 不得返回部分数据。释放路径除外：`WaitIdle()`、`Shutdown()` 与 `Destroy()` 仍可调用（`Destroy` 对已失效句柄返回 `StaleHandle` 且不崩溃），用于无泄漏退出；`Shutdown` 释放包括 SwapChain 在内的全部对象。
- `WaitIdle()` 等待所有队列与延迟回收完成；只能在初始化、关闭、设备重建路径调用。渲染器通用模块出现 `WaitIdle` 属 CI 违规（与 T-01 同一规则）。
- `Shutdown()` 内部按"停止接受新提交 → 等待队列空闲 → 回收全部待删资源 → 销毁原生对象"顺序执行；若仍有 CommandList 处于 `Recording`，先标记为 `Invalid` 并输出诊断，不得崩溃。
- `Shutdown()` 默认不销毁通过受控导入接口（见 2.3，如 `WrapNativeTexture`）导入的外部对象；若导入时声明 `transferOwnership=true`，所有权已转移给 Device，由 `Destroy`/`Shutdown` 按正常资源释放。导入对象的所有权在导入时已显式声明。
- `Shutdown()` 成功后 `GetId()` 仍返回原 `DeviceId`：旧句柄若被交给已关闭的 Device 得到 `InvalidState`（状态检查优先），若被交给其他 Device 则因 `DeviceId` 不同得到 `ForeignHandle`，不会被误判为有效句柄。
- `CreateBindlessHeap` 要求 `Caps.bindless=true`，各分项容量不超过对应的 `Caps.maxBindless*`，且四项容量之和不超过 `Caps.maxBindlessDescriptors`；超出返回 `Unsupported`，不得静默截断。
- `CreateTransientPool` 要求 `Caps.memoryAliasing=true`；同一 Device 同时只允许一个活动池，重复创建返回 `InvalidState`。`Destroy(Handle<TransientResourcePool>)` 在池处于活动帧（`frameActive_ == true`）时先强制收尾当前帧（若仍有未闭合 pass 则 Debug 告警并强制闭合），再按 4.1 水位延迟回收；未开帧（`frameActive_ == false`）时直接按水位延迟回收，不因未开帧返回 `InvalidState`。
- `CreateAccelerationStructure` 要求 `Caps.rayTracing=true || Caps.rayQuery=true`；`allowUpdate=true` 需 `Caps.rayTracingUpdate`，`allowCompaction=true` 需 `Caps.rayTracingCompaction`，不满足返回 `Unsupported`。
- `CreateRayTracingPipeline` 要求 `Caps.rayTracing=true`，`groups` 至少含一个 RayGen 组；`maxRecursionDepth == 0` 返回 `InvalidArgument`，大于 `Caps.maxRayRecursionDepth` 返回 `Unsupported`。
- `CreateShaderBindingTable` 要求 `Caps.rayTracing=true`，且 `pipeline` 有效并处于 `Ready`；区域计数为 0 的区域合法，但 RayGen 区域计数必须 ≥ 1，否则 `InvalidArgument`。
- `CreateSwapChain` 由后端内部实现并注册入 `Device` 槽位表：`width == 0 || height == 0 || imageCount == 0` 或启用呈现的真实后端传入空 `nativeSurface` 返回 `InvalidArgument`；不支持的 `PresentMode` 返回 `Unsupported`；创建成功后所有权归 `Device`。
- `Destroy(Handle<CommandList>)` 对 `Recording` 状态的列表先标记 `Invalid` 并丢弃录制内容（Debug 告警），对 `Submitted` 未完成的列表按提交水位延迟回收；对 `Initial/Executable` 直接回收。
- `Fence` 仅作为队列内部时间线存在，由队列拥有并随 `Device::Shutdown()` 统一释放（不提供独立的 `CreateFence`/`GetFence`/`Destroy(Handle<Fence>)`）；CPU 侧完成性查询与等待统一经 `SubmissionToken` 与 `IsTokenComplete`/`WaitForToken`。
- `GetAccelerationStructureBuildSizes` 只读、任意线程可调用；`out` 不得为空，否则 `InvalidArgument`。`Shutdown` 后调用返回 `InvalidState`。
- `GetAccelerationStructure` 对无效/过期句柄返回 `nullptr`；返回对象生命周期与 Device 相同，调用者不得释放。
- `GetAccelerationStructureCompactedSize` 仅在源 AS 已完成构建且 `allowCompaction=true` 时可用；未完成构建返回 `NotReady`，`allowCompaction=false` 返回 `Unsupported`，`out` 为空返回 `InvalidArgument`。
- `CreateAccelerationStructure` 的 `explicitSize > 0` 仅用于 Compact 目标：此时 `geometries` 与 `maxInstanceCount` 均被忽略（由 `compactSource` 继承）、`compactSource` 必须有效且与目标同类型、`type` 必须与源 AS 相同，且 `allowUpdate`/`allowCompaction` 必须为 `false`，否则 `InvalidArgument`。
- 两个工厂失败时都必须保持 `out` 无效，不得返回半初始化对象。

### 5.3 CommandList

```cpp
enum class CommandListState : uint32_t {
    Initial = 0,
    ReadyForBegin = Initial,  // 别名：初始态或 Reset 后的就绪态
    Recording = 1,            // 已 Begin，位于 RenderPass 之外
    InsideRenderPass = 2,     // 已 BeginRenderPass（Secondary 自 Begin 起即处于此态）
    Executable = 3,           // 已 End，产出不可变 IR，等待提交
    Submitted = 4,            // 已提交；对应 SubmissionToken 完成前禁止 Reset/销毁复用
    Invalid = 5,              // Shutdown 期间由 Recording 转换产生
};

// CommandListDesc 中的 level / inheritance 字段（定义于 descs.h）
enum class CommandListLevel : uint32_t {
    Primary = 0,    // 可直接提交至 Queue::Submit，可开启/结束 RenderPass 并执行 Secondary
    Secondary = 1,  // 用于 RenderPass 内多线程并行录制，由 Primary::ExecuteSecondary 按序汇入
};

struct RenderPassInheritanceDesc {
    std::span<const Format> colorFormats;
    Format depthStencilFormat = Format::Undefined;
    uint32_t sampleCount = 1;
    bool depthReadOnly = false;
    Rect renderArea{};
};

// 时间戳点位；后端映射到最接近的管线阶段（Vulkan 需要阶段信息，D3D12 忽略）
enum class TimestampPoint : uint32_t {
    TopOfPipe, BottomOfPipe, VertexShader, FragmentShader, ComputeShader, Transfer
};

class CommandList {
public:
    [[nodiscard]] virtual Result Begin() = 0;
    [[nodiscard]] virtual Result End() = 0;
    [[nodiscard]] virtual Result Reset() = 0;
    virtual CommandListState GetState() const = 0;
    virtual CommandListLevel GetLevel() const = 0;

    virtual void SetPipeline(Handle<Pipeline>) = 0;
    virtual void SetBindingSet(uint32_t slot, Handle<BindingSet>) = 0;
    // 按 (setSlot, bindingBase) 设置 Bindless 表；bindingBase 起始的 4 个槽位由该表占用
    virtual void SetBindlessHeap(uint32_t setSlot, uint32_t bindingBase, Handle<BindlessHeap>) = 0;
    virtual void SetPushConstants(uint32_t offset, std::span<const std::byte>) = 0;

    virtual void SetVertexBuffer(uint32_t slot, Handle<Buffer>, uint64_t offset) = 0;
    // 批量设置连续槽位；buffers 与 offsets 长度必须一致，且 firstSlot + size <= Caps.maxVertexBuffers
    virtual void SetVertexBuffers(uint32_t firstSlot,
                                  std::span<const Handle<Buffer>> buffers,
                                  std::span<const uint64_t> offsets) = 0;
    virtual void SetIndexBuffer(Handle<Buffer>, uint64_t offset, IndexFormat) = 0;

    virtual void SetViewport(const Viewport&) = 0;
    virtual void SetScissor(const Rect&) = 0;

    // 动态状态：未调用时取固定默认值（见下）
    virtual void SetStencilReference(uint8_t reference) = 0;
    virtual void SetBlendConstants(std::span<const float, 4> rgba) = 0;

    virtual void BeginRenderPass(const RenderPassDesc&) = 0;
    virtual void EndRenderPass() = 0;
    virtual void ExecuteSecondary(std::span<CommandList* const> secondaries) = 0;

    virtual void Draw(uint32_t vertexCount, uint32_t instanceCount,
                      uint32_t firstVertex, uint32_t firstInstance) = 0;
    virtual void DrawIndexed(uint32_t indexCount, uint32_t instanceCount,
                             uint32_t firstIndex, int32_t vertexOffset,
                             uint32_t firstInstance) = 0;
    virtual void DrawIndirect(Handle<Buffer> args, uint64_t offset,
                              uint32_t drawCount, uint32_t stride) = 0;
    virtual void DrawIndexedIndirect(Handle<Buffer> args, uint64_t offset,
                                     uint32_t drawCount, uint32_t stride) = 0;
    // GPU 计数间接索引绘制：实际绘制次数由 countBuffer[countOffset] (uint32) 给出并受 maxDrawCount 钳位（需 Caps.multiDrawIndirectCount）
    virtual void DrawIndexedIndirectCount(Handle<Buffer> args, uint64_t argsOffset,
                                          Handle<Buffer> countBuffer, uint64_t countOffset,
                                          uint32_t maxDrawCount, uint32_t stride) = 0;
    virtual void Dispatch(uint32_t x, uint32_t y, uint32_t z) = 0;
    virtual void DispatchIndirect(Handle<Buffer> args, uint64_t offset) = 0;
    // 网格着色（仅 Mesh/Task 管线）
    virtual void DispatchMesh(uint32_t x, uint32_t y, uint32_t z) = 0;
    virtual void DispatchMeshIndirect(Handle<Buffer> args, uint64_t offset) = 0;

    // 光追
    virtual void SetRayTracingPipeline(Handle<RayTracingPipeline>) = 0;
    virtual void BuildAccelerationStructure(const AccelerationStructureBuildDesc&) = 0;
    virtual void CopyAccelerationStructure(Handle<AccelerationStructure> dst,
                                           Handle<AccelerationStructure> src,
                                           AccelerationStructureCopyMode mode) = 0;
    virtual void DispatchRays(const DispatchRaysDesc&) = 0;
    virtual void DispatchRaysIndirect(const DispatchRaysIndirectDesc&) = 0;

    virtual void CopyBuffer(Handle<Buffer> dst, uint64_t dstOffset,
                            Handle<Buffer> src, uint64_t srcOffset, uint64_t size) = 0;
    virtual void CopyTexture(const CopyTextureDesc&) = 0;
    virtual void CopyBufferToTexture(const CopyBufferTextureDesc&) = 0;
    virtual void CopyTextureToBuffer(const CopyBufferTextureDesc&) = 0;
    // 多采样解析：src.sampleCount > 1，dst 必须为 1；仅允许在 RenderPass 外调用
    virtual void ResolveTexture(const ResolveTextureDesc&) = 0;
    virtual void ClearRenderTarget(Handle<TextureView>, const ClearValue&) = 0;
    virtual void ClearDepthStencil(Handle<TextureView>, float depth, uint8_t stencil) = 0;
    // 缓冲填充；offset/size 需满足 4 字节对齐，size 必须为 4 的倍数
    virtual void ClearBuffer(Handle<Buffer>, uint64_t offset, uint64_t size, uint32_t value) = 0;

    // 查询：Begin/End 必须配对；时间戳使用 WriteTimestamp
    virtual void ResetQueryPool(Handle<QueryPool>, uint32_t first, uint32_t count) = 0;
    virtual void BeginQuery(Handle<QueryPool>, uint32_t index) = 0;
    virtual void EndQuery(Handle<QueryPool>, uint32_t index) = 0;
    virtual void WriteTimestamp(Handle<QueryPool>, uint32_t index,
                                TimestampPoint point = TimestampPoint::BottomOfPipe) = 0;

    // 标记 SwapChain 图像准备呈现（在 EndRenderPass 后、End 前录制）；
    // 自动模式下由提交期屏障解析器插入 RenderTarget/其他状态 → Present 转换，手动模式下须配套显式屏障
    virtual void PrepareForPresent(Handle<SwapChain>, uint32_t imageIndex) = 0;

    // 默认由 RHI 自动插入屏障；开启手动模式后由用户调用
    virtual void ResourceBarrier(const BarrierDesc&) = 0;
    virtual void ResourceBarriers(std::span<const BarrierDesc>) = 0; // 批处理，语义等同逐条调用

    virtual void BeginDebugLabel(const char* name) = 0;
    virtual void EndDebugLabel() = 0;
};
```

**状态规则：**

| 当前状态 | 允许操作 | 结果状态 |
|---|---|---|
| Initial（`ReadyForBegin`） | Begin（Primary） | Recording |
| Initial（`ReadyForBegin`） | Begin（Secondary，按 `inheritance` 初始化附件格式与 `renderArea`） | InsideRenderPass |
| Recording | 录制 RenderPass 外命令、End | Recording / Executable |
| Recording | BeginRenderPass（Primary） | InsideRenderPass |
| InsideRenderPass | 录制 RenderPass 内命令；Primary 可 `ExecuteSecondary` | InsideRenderPass |
| InsideRenderPass | EndRenderPass（Primary） | Recording |
| InsideRenderPass | End（仅 Secondary；Primary 未 `EndRenderPass` 即 End 返回 `InvalidState`） | Executable |
| Recording / InsideRenderPass | Reset（丢弃内容，Debug 告警） | Initial |
| Executable | Submit（仅 Primary；Secondary 直接提交返回 `ValidationFailed`） | Submitted |
| Executable | Reset（丢弃已录制内容） | Initial |
| Submitted | 对应 `SubmissionToken` 完成后 Reset | Initial |
| Submitted | 未完成时 Reset / Begin / End / 再次 Submit | 拒绝，`AlreadyInUse` |
| Initial / Executable | Destroy（Device 级） | 直接回收（句柄立即失效） |
| Recording / InsideRenderPass | Destroy（Device 级；Debug 告警并丢弃录制内容） | 丢弃录制内容并回收（句柄立即失效） |
| Submitted | Destroy（Device 级） | 按提交水位延迟回收（句柄立即失效） |
| Invalid（`Shutdown` 期间 Recording 转换产生） | 任意操作（含 Destroy） | 拒绝，`InvalidState` |

禁止在 `Recording`/`InsideRenderPass` 外录制命令；禁止重复 `End`；禁止未 `End` 提交。所有违反状态机的调用通过 Debug 层输出 `ValidationFailed`/`InvalidState` 诊断（录制类命令返回 `void`，见 4.7），Release 下行为未定义。

**主/次级命令列表（Primary / Secondary）：**

- `CommandListDesc.level` 默认为 `Primary`；`Secondary` 必须提供 `inheritance`（`RenderPassInheritanceDesc`），且只能录制 RenderPass 内允许的命令（绑定、动态状态、`Draw*`/`DispatchMesh*`），禁止嵌套 `ExecuteSecondary`、`BeginRenderPass`/`EndRenderPass` 及任何 RenderPass 外命令。
- Secondary 在 `Begin` 时按 `inheritance.renderArea` 初始化视口/裁剪，绑定点状态独立于 Primary；录制期间不得隐式修改 Primary 的绑定状态。
- `ExecuteSecondary` 仅允许 Primary 在 `InsideRenderPass` 状态调用；传入的每个 Secondary 必须属于同一 Device、处于 `Executable`、无录制期错误，且 `colorFormats`/`depthStencilFormat`/`sampleCount`/`depthReadOnly` 与当前 Pass 完全一致，否则 Debug 层报 `ValidationFailed` 并拒绝汇入。
- Secondary 不能直接提交给 `Queue::Submit`；其提交水位随所属 Primary，Primary 的 `SubmissionToken` 完成前被引用的 Secondary 同样不得 `Reset`。多线程分配与回收见 5.19 `CommandContext`，并行录制模型与跨后端回退见 4.3。

**自动屏障策略：**

- `CommandListDesc::automaticBarriers == Enabled`（或 `Inherit` 且 `DeviceDesc.enableAutomaticBarriersDefault == true`）时，RHI 根据绑定与绘制用途自动插入屏障；`Disabled` 时完全由调用者负责。
- 设为 `Disabled` 时，用户必须显式调用 `ResourceBarrier`。
- 自动模式不得静默忽略手动屏障；手动模式不得偷偷插入自动屏障。
- 录制期只记录用途与局部状态；提交期按提交顺序解析并发射屏障（见 4.2）。
- 手动屏障在自动模式下仍参与冲突检测：若手动转换的目标状态与后续自动推断不一致，Debug 层报错而不是"自动纠正"。

**命令合法性（录制期校验）：**

> 本节除 `Begin/End/Reset` 外的命令均返回 `void`；条目中的“返回 X”指 Debug 层诊断码（经 `DebugLayer` 输出，不进入 `GetLastError`），Release 下不保证拦截，违反当属使用错误。

- 绘制前必须已 `SetPipeline`，且该管线所需的绑定集均已设置；缺失时 Debug 层告警。
- Copy 与 `ResolveTexture` 的源资源必须声明 `CopySrc`，目标必须声明 `CopyDst`，否则 `ValidationFailed`。`CopyBuffer` 要求 `size > 0`、`srcOffset`/`dstOffset`/`size` 均为 4 字节倍数（与 5.1、5.5 契约 11 对齐）、`srcOffset + size <= src.size`、`dstOffset + size <= dst.size`，且禁止 `src == dst`（D3D12 下同一缓冲无法同时处于 `COPY_SOURCE` 与 `COPY_DEST`，自拷贝须经中转缓冲）；`CopyTexture` 要求 `src.sampleCount == dst.sampleCount`（采样数不同须走 `ResolveTexture`）、源/目标格式兼容（颜色格式仅允许完全相同格式或仅 sRGB 编码差异的同布局格式，如 `RGBA8Unorm` ↔ `RGBA8UnormSrgb`、`BGRA8Unorm` ↔ `BGRA8UnormSrgb`，跨格式位重解释须走缓冲中转或 `allowedViewFormats` 视图；深度/模板纹理仅允许与同格式深度/模板纹理互相拷贝，禁止深度与颜色跨类拷贝），禁止 `src == dst` 且为同一 `mip`/`arrayLayer` 的同子资源自拷贝（跨不同 `mip` 或 `arrayLayer` 允许），组合深度/模板格式（`depth && stencil`）仅允许 `aspect == All`，深度/模板纹理及多采样纹理（`sampleCount > 1`）仅允许整子资源拷贝（`srcOffset == dstOffset == (0,0,0)` 且 `extent == 对应 mip 完整尺寸`，以满足 Vulkan/D3D12 约束），压缩格式还须满足 `srcOffset`/`dstOffset` 按块尺寸对齐、`extent` 按块尺寸对齐或满足 `offset + extent == 对应 mip 尺寸`；`CopyBufferToTexture`/`CopyTextureToBuffer` 要求目标/源纹理满足 `sampleCount == 1`（多采样纹理须先 `ResolveTexture`），除满足 5.5 契约 11 的块对齐约束（`bufferOffset` 与 `rowPitch` 按 `GetFormatInfo(format, aspect).bytesPerBlock` 对齐，`rowPitch` 覆盖区域，压缩格式 `textureOffset` 按块尺寸对齐、`extent` 按块尺寸对齐或满足 `textureOffset + extent == 当前 mip 尺寸`）外，还须满足 `bufferOffset` 为 `Caps.minBufferCopyOffsetAlignment` 倍数（深度/模板格式同时须满足 4 字节对齐）、非 0 `rowPitch`（及紧密排列推导值）为 `Caps.minBufferCopyRowPitchAlignment` 倍数；3D 纹理非 0 `slicePitch` 须 `>= 解析后的 rowPitch * 块行数` 且为解析后 `rowPitch` 的整数倍；若为非紧密 Z 切片（`slicePitch != 解析后的 rowPitch * 块行数`），还须同时为 `Caps.minBufferCopyOffsetAlignment` 的倍数（以保证 D3D12 按 Z 切片拆分 `CopyTextureRegion` 时各切片偏移合法），且 `bufferOffset + 总跨距占用字节数 <= buffer.size`；`CopyTexture`/`CopyBufferToTexture`/`CopyTextureToBuffer`/`ResolveTexture` 均要求 `Offset3D` 各分量 `>= 0`、`Extent3D` 各分量 `> 0` 且 `offset + extent <= 对应 mip 尺寸`；不满足均返回 `InvalidArgument`。
- `BeginRenderPass`/`EndRenderPass` 必须严格配对；RenderPass 内部禁止任何拷贝命令（`CopyBuffer`/`CopyTexture`/`CopyBufferToTexture`/`CopyTextureToBuffer`）、`ClearBuffer`、`ResolveTexture`、`ClearRenderTarget`/`ClearDepthStencil`、`ResetQueryPool`、`WriteTimestamp`、`PrepareForPresent` 以及 `ResourceBarrier`/`ResourceBarriers`（与后端能力无关，统一按契约拒绝）。
- `ClearBuffer` 仅允许 `MemoryType::GpuOnly` 缓冲（`Upload`/`Readback` 返回 `InvalidArgument`），`size == 0` 表示从 `offset` 到缓冲末尾；`offset` 与解析后 `size`（须 `> 0`）必须为 4 的倍数且不越界：在 `QueueType::Copy` 队列上必须声明 `BufferUsage::CopyDst` 并处于 `CopyDst`（禁止在 Copy 队列使用 `StorageReadWrite`）；在 `Graphics`/`Compute` 队列上要求声明 `BufferUsage::CopyDst`（自动模式下按后端实现转换为 `CopyDst` 或 `StorageReadWrite`；手动模式下统一以 `CopyDst` 作为跨后端便携状态，后端不得要求未声明 `BufferUsage::Storage` 的缓冲具备 UAV 能力，亦不得在手动模式下插入隐藏的 `CopyDst ↔ Storage` 状态转换）。
- `ClearRenderTarget` 与 `ClearDepthStencil` 必须在 RenderPass 外调用：`ClearRenderTarget` 要求目标纹理声明 `TextureUsage::ColorAttachment`、处于 `RenderTarget` 状态且 `ClearValue.kind == Kind::Color`；`ClearDepthStencil` 要求目标纹理声明 `TextureUsage::DepthStencil`、处于 `DepthWrite` 状态且视图 `aspect == All`（与空 RenderPass 清屏契约一致）；两者传入的 `TextureView` 解析后均须满足 `mipCount == 1`（自动模式下由提交期屏障解析器插入转换，手动模式下由调用者显式转换；违反返回 `ValidationFailed`/`InvalidArgument`）。
- `BeginRenderPass` 至少包含一个颜色附件或 `hasDepthStencil=true`（空 RenderPass 返回 `InvalidArgument`），所有颜色附件视图须有效且源纹理声明 `TextureUsage::ColorAttachment`，`hasDepthStencil=true` 时 `depthStencil.view` 须有效且源纹理声明 `TextureUsage::DepthStencil`、格式含深度或模板平面；所有颜色附件、深度/模板附件及 `resolveView` 视图解析后均须满足 `mipCount == 1`（否则 `InvalidArgument`）；当附件的 `loadOp == LoadOp::Clear` 时，颜色附件须满足 `clear.kind == Kind::Color`，深度/模板附件须满足 `clear.kind == Kind::DepthStencil`（否则 `InvalidArgument`）；所有有效附件在对应 mip 层的尺寸 `(width, height)`、`sampleCount` 与解析后的 `arrayLayerCount` 均必须完全一致（以兼容 D3D12 `OMSetRenderTargets` 约束，否则 `InvalidArgument`）；对于 `Graphics`/`Mesh` 管线，在 RenderPass 内调用 `SetPipeline`（以及在 `Draw*`/`DispatchMesh*` 执行前）校验管线的 `sampleCount`、`renderTargetFormats`（数量与逐项格式）及 `depthFormat` 与当前 Pass 附件完全一致，不一致返回 `ValidationFailed`；`Compute` 管线在 RenderPass 外绑定，不参与附件校验。
- `RenderPassAttachment.readOnly=true` 仅允许用于深度/模板附件：其 `loadOp` 必须为 `LoadOp::Load`（禁止 `LoadOp::Clear`/`LoadOp::DontCare`）、`storeOp` 必须为 `StoreOp::Store`（禁止 `StoreOp::DontCare`，Vulkan 后端在内部映射为 `VK_ATTACHMENT_STORE_OP_NONE` 以避免只读布局下的写访问冲突）且 `resolveView` 必须为空（否则 `InvalidArgument`）；Pass 内该附件按 `DepthRead` 处理，此时 `PipelineDesc.depthStencil.depthWrite` 必须为 `false`，且若 `stencilEnable=true` 则 `front`/`back` 亦不得写入模板（`writeMask == 0` 或全部 `StencilOp::Keep`），否则 `ValidationFailed`；颜色附件设置 `readOnly` 返回 `InvalidArgument`。`readOnly=false` 的深度/模板附件在 Pass 入口统一按 `DepthReadWrite` 处理（手动模式下入口前置状态为 `DepthWrite` 或 `DepthReadWrite` 均合法兼容）。
- `RenderPassAttachment.resolveView` 有效时，`EndRenderPass` 隐式执行解析；`Caps.msaaResolve=false` 时带 `resolveView` 的 Pass 返回 `Unsupported`，调用者需改用 `ResolveTexture`。`resolveView` 在 `BeginRenderPass` 入口统一按 `RenderTarget`（颜色）或 `DepthWrite`/`DepthReadWrite`（深度/模板）状态处理（自动模式据此插入转换，手动模式由调用者显式转换），而不使用专用于 Pass 外显式 `ResolveTexture` 的 `ResolveDst`（避免与 Vulkan 隐式解析要求 `COLOR_ATTACHMENT_OPTIMAL`/`DEPTH_STENCIL_ATTACHMENT_OPTIMAL` 冲突；D3D12 后端在 `EndRenderPass` 执行 `resolveView` 解析时，允许在内部完成 `RenderTarget`/`DepthReadWrite` ↔ `ResolveSrc`/`ResolveDst` 或深度着色器模拟所需的临时状态适配并在 `EndRenderPass` 结束前恢复，不改变调用者视角状态）。
- 动态状态默认值固定为：每次 `BeginRenderPass` 自动将视口/裁剪重置为当前 `RenderPassDesc.renderArea`（仅当 `x == 0 && y == 0 && width == 0 && height == 0` 时表示取附件统一尺寸，其余单维为 0 或 `x/y != 0` 而宽高为 0 的组合均返回 `InvalidArgument`，确保跨 Pass 与 Metal 行为一致）；`stencilReference=0`、`blendConstants={0,0,0,0}` 在 `CommandList::Reset` 后恢复默认值，禁止跨 `Reset` 残留。`SetViewport` 要求 `width > 0 && height > 0` 且 `0.0f <= minDepth <= maxDepth <= 1.0f`；`SetScissor` 与 `RenderPassDesc.renderArea` 的 `Rect` 要求 `x >= 0 && y >= 0`；不满足均返回 `InvalidArgument`。
- `SetVertexBuffer`/`SetVertexBuffers` 要求缓冲声明 `BufferUsage::Vertex`、`offset < buffer.size` 且槽位 `< Caps.maxVertexBuffers`，`SetVertexBuffers` 的 `buffers` 与 `offsets` 长度必须一致，同一槽位重复设置以最后一次为准；`SetIndexBuffer` 要求缓冲声明 `BufferUsage::Index`、`offset` 按 `IndexFormat`（`UInt16` 2 字节、`UInt32` 4 字节）对齐且 `< buffer.size`；`DrawIndexed`/`DrawIndexedIndirect`/`DrawIndexedIndirectCount` 前必须已绑定有效索引缓冲，不满足返回 `ValidationFailed`/`InvalidArgument`。
- 间接绘制/分发参数缓冲必须声明 `BufferUsage::Indirect` 且处于 `IndirectArgument` 状态，`offset` 须为 4 字节倍数且不越过缓冲末尾：`DrawIndirect` 参数布局为 `4×uint32`（`vertexCount, instanceCount, firstVertex, firstInstance`），`stride >= 16` 且为 4 的倍数；`DrawIndexedIndirect` / `DrawIndexedIndirectCount` 参数布局为 `5×uint32`（`indexCount, instanceCount, firstIndex, int32 vertexOffset, firstInstance`），`stride >= 20` 且为 4 的倍数；`DrawIndexedIndirectCount` 额外要求 `countBuffer` 有效、声明 `BufferUsage::Indirect` 且处于 `IndirectArgument` 状态、`countOffset` 为 4 字节倍数且 `countOffset + 4 <= countBuffer.size`；`DispatchIndirect` 参数布局为 `3×uint32`（`groupCountX/Y/Z`）。`drawCount == 0` / `maxDrawCount == 0` 为合法 no-op（仍校验句柄、对齐与状态）；`drawCount > Caps.maxDrawIndirectCount` 或 `maxDrawCount > Caps.maxDrawIndirectCount` 返回 `Unsupported`，`stride`/对齐/越界不满足返回 `InvalidArgument`。
- `Caps.indirectDraw=false` 时 `DrawIndirect`/`DrawIndexedIndirect` 返回 `Unsupported`；`Caps.multiDrawIndirectCount=false` 时 `DrawIndexedIndirectCount` 返回 `Unsupported`；`Caps.indirectDispatch=false` 时 `DispatchIndirect` 返回 `Unsupported`。
- `Caps.timestampAtBlit=false` 时，在 Copy 队列的 CommandList 上调用 `WriteTimestamp` 返回 `Unsupported`。
- `BeginRenderPass` 的 `colorAttachments.size()` 不得超过 `Caps.maxColorAttachments`，否则返回 `Unsupported`。
- `BeginRenderPass` 的附件尺寸与 `renderArea` 不得超过 `Caps.maxFramebufferWidth/maxFramebufferHeight`（`kUnlimited` 表示不限制），超出返回 `Unsupported`；`renderArea` 必须落在附件尺寸范围内，否则返回 `InvalidArgument`。
- 绑定点隔离与失效规则：`CommandList` 按三个独立绑定点（**Graphics/Mesh**、**Compute**、**RayTracing**）分别维护当前管线、已绑定的 `BindingSet`/`BindlessHeap` 与 PushConstant 状态；切换至不兼容的 `PipelineLayout` 后，该绑定点受影响的槽位与 PushConstant 视为未定义，绘制/分发前必须重新设置。`SetBindingSet`/`SetBindlessHeap`/`SetPushConstants` 作用于当前最近一次 `SetPipeline`/`SetRayTracingPipeline` 对应的绑定点（未绑定任何管线时调用返回 `ValidationFailed`；跨绑定点切换后如 Compute → Graphics → 复用原 Compute 管线，若需更新目标绑定点的绑定集或 PushConstant，须先再次调用对应的 `SetPipeline`/`SetRayTracingPipeline` 切回活跃绑定点）。
- 每次 `SetPushConstants` 的 `offset` 与 `size` 必须为 4 字节倍数，且 `[offset, offset + size)` 必须落在当前绑定点 `PipelineLayoutDesc.pushConstantSize` 内（`size == 0` 为合法 no-op，仍校验 `offset` 4 字节对齐且 `<= pushConstantSize`），不满足返回 `InvalidArgument`；允许在不同绘制/分发前重复写入同一范围，以最后一次写入为准。
- 查询的 `BeginQuery`/`EndQuery` 必须严格配对，且仅允许 `QueryType::Occlusion` 或 `QueryType::PipelineStatistics`（用于 `Timestamp` 池返回 `ValidationFailed`），其中 `Occlusion` 仅允许在 RenderPass 内调用（RenderPass 外调用返回 `ValidationFailed`）；`WriteTimestamp` 仅允许 `QueryType::Timestamp`（用于非 `Timestamp` 池返回 `ValidationFailed`），且仅允许在 RenderPass 外调用（RenderPass 内调用返回 `ValidationFailed`，Pass 级耗时在 `BeginRenderPass` 前与 `EndRenderPass` 后成对采集）。
- 查询池在再次写入前必须 `ResetQueryPool`；`ResetQueryPool` 要求 `count > 0` 且 `first + count <= QueryPoolDesc.count`（否则 `InvalidArgument`），正在被 GPU 使用的查询池不得调用 `ResetQueryPool`，否则 `ValidationFailed`（`Device::Destroy(Handle<QueryPool>)` 走 4.1 延迟销毁水位协议）。
- 单条查询索引必须小于 `QueryPoolDesc.count`；越界返回 `InvalidArgument`。
- `PrepareForPresent(swapChain, imageIndex)` 必须在 RenderPass 外调用，且 `swapChain` 有效（无效/过期返回 `InvalidHandle`/`StaleHandle`）、`imageIndex < GetImageCount()`（越界返回 `InvalidArgument`）且该图像当前处于已 `AcquireNextImage` 未 `Present` 状态（否则 `InvalidState`）；自动模式下由提交期屏障解析器插入 `→ Present` 转换，手动模式下不插入隐式屏障，仅作为 Debug 层断言该图像已处于 `Present` 状态的呈现标记。
- 队列命令权限矩阵：`QueueType::Graphics` 支持全部图形、计算、拷贝、查询、光追与网格命令；`QueueType::Compute` 仅支持计算管线绑定与 `Dispatch`/`DispatchIndirect`、绑定集/`SetBindlessHeap`/PushConstant、拷贝命令、`ClearBuffer`、时间戳查询（`WriteTimestamp`/`ResetQueryPool`）、屏障与调试标签，禁止 RenderPass、`Draw*`、动态图形状态、`ResolveTexture`、`ClearRenderTarget`/`ClearDepthStencil`、`PrepareForPresent`、`Occlusion`/`PipelineStatistics` 查询（`BeginQuery`/`EndQuery`）及光追/网格命令；`QueueType::Copy` 仅支持拷贝命令、`ClearBuffer`、屏障、调试标签及（`Caps.timestampAtBlit=true` 时的）`WriteTimestamp`/`ResetQueryPool`，禁止所有管线/绘制/分发/RenderPass/Resolve/ClearRenderTarget/ClearDepthStencil/PrepareForPresent/光追/网格命令。违反队列权限返回 `Unsupported`。
- `DispatchRays`/`DispatchRaysIndirect` 前必须 `SetRayTracingPipeline` 且绑定已 `Build` 的 SBT；缺失或 SBT 未构建返回 `ValidationFailed`。dispatch 的四个区域索引必须合法：`rayGenIndex < rayGenRecords`；对于 `Miss`/`Hit`/`Callable` 区域，记录数为 0 时对应索引必须为 0（表示不使用该区域，非 0 返回 `InvalidArgument`），记录数 `> 0` 时须满足 `index < recordCount`，越界返回 `InvalidArgument`。
- `DispatchRays` 的 `width*height*depth` 不得超过 `Caps.maxRayDispatchInvocations`（`kUnlimited` 表示 RHI 不额外限制总调用数，仍受后端单维最大尺寸约束）；任一维为 0 返回 `InvalidArgument`。
- `Draw`/`DrawIndexed`/`DrawIndirect`/`DrawIndexedIndirect`/`DrawIndexedIndirectCount` 必须在 RenderPass 内录制且已绑定 `PipelineType::Graphics` 管线；`DispatchMesh`/`DispatchMeshIndirect` 必须在 RenderPass 内录制且已绑定 `PipelineType::Mesh` 管线；`Dispatch`/`DispatchIndirect` 与 `DispatchRays`/`DispatchRaysIndirect` 必须在 RenderPass 外录制（分别要求已绑定 `PipelineType::Compute` 管线与 `RayTracingPipeline` + 已 `Build` 的 SBT）；违反返回 `ValidationFailed`。`Draw`/`DrawIndexed` 的 `vertexCount`/`indexCount`/`instanceCount` 或 `Dispatch`/`DispatchMesh` 的任一维度为 0 时为合法 no-op（仍执行上述管线、绑定与 RenderPass 状态校验）。
- `BuildAccelerationStructure`/`CopyAccelerationStructure` 不得在 RenderPass 内录制；同一 AS 的连续构建/更新按命令顺序执行，后一次读取必须位于构建之后（同队列由命令顺序与自动/手动屏障保证，跨队列须经 `waitTokens` 等待构建 token）。
- `DispatchRaysIndirect` 的 `args` 缓冲必须声明 `BufferUsage::Indirect | BufferUsage::Storage`（兼容 D3D12 通过前置 Compute 着色器将 3×uint32 与 SBT 拼装为 104 字节 `D3D12_DISPATCH_RAYS_DESC` 的约束；D3D12 后端在拼装时须保存并恢复当前 Compute 绑定点状态，并在手动模式下于命令结束前恢复 `args` 的 `IndirectArgument` 状态）且处于 `IndirectArgument` 状态，布局为 3×uint32（width/height/depth）；`DispatchMeshIndirect` 要求 `Caps.meshShaderIndirect=true`，参数缓冲声明 `BufferUsage::Indirect` 且处于 `IndirectArgument` 状态，布局为 3×uint32（groupCountX/Y/Z），当前仅支持单条间接网格分发。两者偏移均须满足 4 字节对齐且不越界，不满足返回 `InvalidArgument`。
- 网格 dispatch 的组数乘积溢出返回 `InvalidArgument`（单组 `workgroupSize` 与输出顶点/图元上限在 5.8 `CreatePipeline` 期校验）。

### 5.4 Queue 与 Fence

```cpp
using FenceValue = uint64_t;

class Fence {
public:
    [[nodiscard]] virtual Result Wait(FenceValue value, uint64_t timeoutNs) = 0; // 超时返回 Timeout
    virtual FenceValue GetCompletedValue() const = 0;
    virtual FenceValue GetLastSignaledValue() const = 0;
};

// 值语义，不持有裸指针；完成性经 Device::IsTokenComplete 查询
struct SubmissionToken {
    DeviceId deviceId = 0;    // 0 表示无效 token
    uint32_t queueId = 0;     // 队列实例 id，由 Device 分配且稳定
    FenceValue value = 0;     // 该次提交对应的完成值

    bool IsValid() const { return deviceId != 0 && queueId != 0 && value != 0; }
};

struct SubmitDesc {
    std::span<CommandList* const> commandLists;

    // Submit 只信号队列内部时间线，完成凭据经 out 返回的 SubmissionToken 表达；
    // 不再接受外部 Fence*，避免跨帧持有裸指针与双重时间线歧义。

    // 跨队列依赖：本批命令开始执行前，等待这些 token 完成
    std::span<const SubmissionToken> waitTokens;

    const char* debugLabel = nullptr;
};

class Queue {
public:
    [[nodiscard]] virtual Result Submit(const SubmitDesc&, SubmissionToken* out = nullptr) = 0;
    [[nodiscard]] virtual Result WaitIdle() = 0;

    virtual QueueType GetQueueType() const = 0;
    virtual Fence* GetTimelineFence() = 0;  // 仅供后端/诊断临时借用；渲染器路径必须用 token，不得保存此指针
    virtual FenceValue GetLastSubmittedValue() const = 0;
    virtual FenceValue GetCompletedValue() const = 0;
};
```

规则：

- 每次 `Submit` 都推进队列内部时间线，并可经 `out` 返回 `SubmissionToken`；`out` 可为空，但 CommandList 的复用判定不依赖调用者是否接收 token。
- `Submit` 内部串行化；若需确定性提交顺序，由调用者使用单一提交线程或外部锁保证。
- `CommandList` 提交后进入 `Submitted` 状态，必须等该次提交在所属队列完成（RHI 内部记录其提交值；可用 `IsTokenComplete` 或队列水位判断）后才能 `Reset` 复用。
- `SubmitDesc.commandLists` 中所有 CommandList 必须处于 `Executable` 状态，否则返回 `ValidationFailed`。
- CommandList 的 `queueType` 必须与目标队列一致，否则返回 `ValidationFailed`。
- `commandLists` 允许为空：此时 `Submit` 只执行 `waitTokens` 等待与信号操作，可用于纯同步。
- `Submit` 只信号队列内部时间线；需要完成凭据时必须通过 `out` 接收 token，未传 `out` 的提交不产生可用 token（不得手工构造）。CPU 侧等待统一使用 `Device::WaitForToken(token, timeoutNs)`，禁止在渲染器路径持有裸 `Fence*` 或等待外部 Fence。
- `waitTokens` 只允许引用同一 Device 内由 `Submit` 或 `AcquireNextImage` 产生的 token；无法识别的 token 返回 `InvalidArgument`。
- `waitTokens` 不得包含本队列尚未提交的未来值（必须已提交）；自依赖（等待同一队列的更大值）视为死锁，Debug 层拒绝。
- `WaitIdle` 仅用于初始化、关闭、设备重建；帧内同步必须使用 token（`Device::WaitForToken`/`IsTokenComplete`），不得以 `WaitIdle` 替代。CI 检查 renderer 通用路径禁止出现 `WaitIdle`。
- 跨队列同步统一由 `waitTokens` 表达；二元信号量（SwapChain 获取/呈现）是后端实现细节，不暴露到 RHI 接口。
- `Fence::Wait` 仅供后端/诊断直接操作时间线，允许超时；超时后不得假定 GPU 已完成，也不得自动重置 Fence。渲染器帧内等待必须使用 `Device::WaitForToken`。
- `Fence` 仅作为队列内部时间线的只读/诊断视图（经 `Queue::GetTimelineFence()` 临时借用，渲染器不得保存）；时间线值只增不减，禁止回绕假设（使用 64 位值）。
- 队列内部时间线从 1 开始（首个 `SubmissionToken.value == 1`）；`value == 0` 仅用于无效 token，`SubmissionToken::IsValid` 依赖此约定。
- `SubmissionToken` 是值语义（`deviceId + queueId + value`），不含任何指针，可安全跨帧保存；完成性只经 `Device::IsTokenComplete` 查询。`Device::Shutdown` 或设备丢失后全部 token 立即失效，`IsTokenComplete` 返回 false，Debug 层对残留 token 报 `StaleHandle`。
- token 只能由 `Submit` 产生或从 `AcquireNextImage` 获得；Device 为每条队列及每个 SwapChain 呈现时间线维护已签发值区间，手工构造或未签发的值视为 `InvalidArgument`（Debug 层直接报错，Release 下 `IsTokenComplete` 返回 false）。
- 跨队列等待只通过 `waitTokens`，且只能引用**同一 Device** 内的 token；不同队列的 `FenceValue` 不可直接比较大小。

### 5.5 UploadManager

```cpp
struct UploadBufferDesc {
    Handle<Buffer> buffer;
    uint64_t offset = 0;
    uint64_t size = 0;                 // 0 表示取 data.size()（与契约 15 一致）
};

struct UploadTextureDesc {
    Handle<Texture> texture;
    uint32_t mip = 0;
    uint32_t arrayLayer = 0;
    TextureAspect aspect = TextureAspect::All; // 深度/模板上传平面（定义见 5.1）
    uint32_t mipCount = 1;             // 一次上传多级时为连续 mip
    uint32_t arrayLayerCount = 1;      // 一次上传多个连续数组层
    Extent3D extent;                   // 目标区域（起始偏移固定为 (0, 0, 0)）；width == 0 && height == 0 && depth == 1（即默认 Extent3D{}）表示整层（含 3D 纹理完整深度），其余含 0 组合或 depth == 0 返回 InvalidArgument；mipCount>1 时指起始 mip（desc.mip）区域，后续逐级减半
    const void* data = nullptr;
    uint64_t dataSize = 0;             // 必须 >= 按 rowPitch/slicePitch/arrayLayerPitch 推导的字节数
    uint64_t rowPitch = 0;             // 0 表示紧密排列（按 GetFormatInfo(format, aspect) 的块尺寸推导）
    uint64_t slicePitch = 0;           // 3D 纹理每 Z 切片字节数；0 表示由 rowPitch * 行数推导
    uint64_t arrayLayerPitch = 0;      // 数组纹理多层上传时每数组层字节数；0 表示由 slicePitch * extent.depth 推导
};

class UploadManager {
public:
    // 立即拷贝用户数据到 RHI 暂存内存；返回后用户数据可释放
    [[nodiscard]] virtual Result UploadBuffer(const UploadBufferDesc&, std::span<const std::byte> data) = 0;
    [[nodiscard]] virtual Result UploadTexture(const UploadTextureDesc&) = 0;

    // 将当前累积上传作为 Copy 命令插入 list 的当前录制点
    [[nodiscard]] virtual Result Flush(CommandList& list) = 0;

    virtual uint64_t GetPendingBytes() const = 0; // 未 Flush 的暂存字节数，用于预算与告警
};
```

契约：

1. `UploadBuffer/UploadTexture` 调用时立即拷贝用户数据到 RHI 暂存内存；调用返回后用户数据可释放。
2. `Flush` 将累积上传作为 Copy 命令插入当前录制点：自动屏障模式下由提交期屏障解析器插入 `→ CopyDst` 及后续读取状态转换；手动屏障模式下仅录制 Copy 命令而不插入隐藏状态转换，目标资源的 `CopyDst` 入口与后续转换由调用者显式 `ResourceBarrier` 负责。
3. 资源句柄在 `UploadBuffer` 后即可用于录制（绑定/绘制），但**在包含 Flush 的提交完成前，不得假设 GPU 数据可见**；同一提交内必须先 Flush 再使用。
4. 若用户在 Flush 之前录制了使用该资源的 Draw/Dispatch，Debug 层报 `ValidationFailed`。
5. 多次 Flush 追加当前待处理上传；空 Flush 为 no-op。
6. 暂存内存生命周期由 UploadManager 管理，直到对应提交的 token 完成。
7. 当前版本默认上传与使用在同一队列；若走 Copy Queue，必须通过 `waitTokens` 建立与 Graphics 的显式依赖。
8. `Flush` 只允许在 `Recording` 状态的 CommandList 上调用；同一 CommandList 的 Flush 不得跨线程并发。
9. `UploadBuffer` 仅允许 `MemoryType::GpuOnly` 缓冲（排除 `Upload`/`Readback` 缓冲，违反返回 `InvalidArgument`）；`UploadTexture` 要求目标纹理满足 `sampleCount == 1`（违反返回 `InvalidArgument`）；上传目标必须声明 `BufferUsage::CopyDst` / `TextureUsage::CopyDst`，且上传区域不得越界，否则返回 `InvalidArgument`。
10. 暂存内存超过预算时返回 `OutOfMemory`，不得静默丢弃或同步等待；渲染器应拆批或提前 Flush。
11. 对齐硬性要求：缓冲区拷贝的 `offset`/`size` 必须是 4 的倍数；`UploadTexture`（经 CPU 侧拷入内部暂存，由 RHI 内部按后端硬件要求对齐）的 `rowPitch`/`slicePitch` 必须覆盖 `extent` 且按 `GetFormatInfo(format, aspect).bytesPerBlock` 对齐，压缩格式 `extent` 须按块尺寸对齐或到达当前 mip 边界（`extent == 当前 mip 尺寸`）；直接 GPU 命令 `CopyBufferToTexture`/`CopyTextureToBuffer` 与 `ReadbackManager::Enqueue` 除上述块对齐外，还须满足 `bufferOffset` 为 `Caps.minBufferCopyOffsetAlignment` 倍数（深度/模板格式同时须满足 4 字节对齐）及行跨距为 `Caps.minBufferCopyRowPitchAlignment` 倍数。`Caps.optimal*Alignment` 只是性能建议，不作为合法性判断依据；不满足硬性要求返回 `InvalidArgument`。
12. `mipCount > 1` 时数据按 mip 顺序紧密连续排列（必须满足 `rowPitch == 0 && slicePitch == 0 && arrayLayerPitch == 0`，传非零步长返回 `InvalidArgument`），第 i 级尺寸为 `max(1, extent >> i)`；若数据非连续、带自定义步长或 mip 尺寸不规则，必须逐 mip 调用 `UploadTexture`。压缩格式一次只能上传一个 mip。
13. `Flush` 插入的 Copy 命令数量由实现决定，但必须满足 4.5 的可见性规则；不得在 RenderPass 内部插入（见 5.3）。
14. `UploadTexture` 的 `data` 不得为空；`dataSize` 必须不小于按 `rowPitch/slicePitch/arrayLayerPitch` 与 `GetFormatInfo(format, aspect)` 推导出的字节数，否则返回 `InvalidArgument`。`arrayLayerCount` 必须落在剩余层数内，`arrayLayerPitch` 非零时必须 `>= 解析后的 slicePitch * extent.depth`（`slicePitch == 0` 时取推导值，允许数组层间对齐填充）。`mipCount > 1` 与 `arrayLayerCount > 1` 禁止同时大于 1（同时大于 1 返回 `InvalidArgument`，请按层或按 mip 分次上传）。
15. `UploadBuffer` 的 `data.size()` 是实际上传字节数；`desc.size == 0` 表示取 `data.size()`，非 0 时必须与 `data.size()` 相等，否则 `InvalidArgument`；`offset + size` 不得越过 Buffer 末尾，且 `offset`/`size` 必须满足契约 11 的 4 字节对齐（不满足时由调用者自行补齐数据）。
16. `UploadTexture` 的 `arrayLayerCount` 与 `arrayLayerPitch` 仅用于数组纹理（`arrayLayers > 1`）；单层 2D 与 3D 纹理中 `arrayLayerCount` 必须为 1、`arrayLayerPitch` 必须为 0（3D 纹理 Z 切片步长使用 `slicePitch`），否则返回 `InvalidArgument`。
17. `UploadTexture` 的 `aspect` 非 `All` 时，源纹理格式必须包含对应深度/模板平面；非深度模板格式只能为 `All`；组合深度/模板格式（`depth && stencil`，如 `D24UnormS8Uint`/`D32FloatS8Uint`）禁止使用 `All`（必须按 `DepthOnly`/`StencilOnly` 分次上传），单平面深度格式（`D16Unorm`/`D32Float`）的 `All` 等价于 `DepthOnly`；违反均返回 `InvalidArgument`。

### 5.6 ReadbackManager

```cpp
struct ReadbackDesc {
    Handle<Buffer> stagingBuffer;      // 必须由 MemoryType::Readback 创建，且 usage 含 CopyDst
    Handle<Texture> texture;           // 目标纹理（与 srcBuffer 二选一）
    uint32_t mip = 0;
    uint32_t arrayLayer = 0;
    TextureAspect aspect = TextureAspect::All; // 深度/模板回读平面
    Extent3D extent;                   // 回读区域（起始偏移固定为 (0, 0, 0)）；width == 0 && height == 0 && depth == 1（即默认 Extent3D{}）表示整层（含 3D 纹理完整深度），其余含 0 组合或 depth == 0 返回 InvalidArgument
    uint64_t bufferOffset = 0;
    uint64_t rowPitch = 0;             // 0 表示由 RHI 按后端对齐要求自动推导并写入 ticket.rowPitch
    Handle<Buffer> srcBuffer{};        // 非空时执行 Buffer -> ReadbackBuffer 异步回读（v1.4，如 GPU 统计计数回读）
    uint64_t srcOffset = 0;            // 源缓冲偏移（须 4 字节对齐）
    uint64_t srcSize = 0;              // 回读字节数（须 > 0 且 4 字节对齐）
};

struct ReadbackTicket {
    SubmissionToken ready;        // 值语义完成凭据（由 Submit 产生）；无效 ticket 的 ready 无效
    Handle<Buffer> stagingBuffer; // 数据所在 Readback 缓冲（Enqueue 或缓冲回读调用者填写）
    uint64_t bufferOffset = 0;    // 数据在 stagingBuffer 中的起始偏移
    uint64_t size = 0;            // 输出字节数（紧密排列后的尺寸）
    uint64_t stagingSize = 0;     // stagingBuffer 中实际占用的跨距字节数；rowPitch==0 时等于 size
    uint64_t rowPitch = 0;        // 源 staging 行跨距；0 表示已紧密排列
    uint32_t tightRowBytes = 0;   // 单行紧密字节数（压缩格式为单块行字节数）；rowPitch==0 时可为 0
    uint32_t rowCount = 0;        // 单层行数（压缩格式为块行数）；rowPitch==0 时可为 0
    Extent3D extent;              // 有效区域（含 depth 层数）；width=0 表示整块
};

class ReadbackManager {
public:
    // 在给定 CommandList 中插入 Copy 命令；调用后仍需提交并等待 ticket
    [[nodiscard]] virtual Result Enqueue(CommandList& list, const ReadbackDesc&,
                                         ReadbackTicket* out) = 0;

    // 为已录制的回读命令补全完成凭据：ready 必须是包含该回读命令的 Submit 返回值；
    // stagingBuffer/bufferOffset/size/stagingSize/rowPitch/tightRowBytes/rowCount/extent 由 Enqueue 填写（缓冲回读由调用者填写），Register 只写入 ready
    [[nodiscard]] virtual Result Register(const SubmissionToken& ready, ReadbackTicket& ticket) = 0;

    // 等待 ticket 完成，并把结果拷贝到 out；超时返回 Timeout
    [[nodiscard]] virtual Result WaitFor(const ReadbackTicket&, std::span<std::byte> out,
                                         uint64_t timeoutNs) = 0;
};
```

契约：

1. 回读目标 `stagingBuffer` 必须是 `MemoryType::Readback` 缓冲且声明 `BufferUsage::CopyDst`。当 `srcBuffer` 为空（纹理回读路径）时，源纹理 `ReadbackDesc::texture` 必须声明 `TextureUsage::CopySrc`、满足 `sampleCount == 1`（多采样纹理须先 `ResolveTexture`）且 `mip < mipLevels`、`arrayLayer < arrayLayers`、`extent` 不越界；当 `srcBuffer` 非空（v1.4 缓冲回读路径）时，`srcBuffer` 必须有效且声明 `BufferUsage::CopySrc`、`srcBuffer != stagingBuffer`、`srcSize > 0`、`srcOffset`/`bufferOffset`/`srcSize` 均为 4 字节倍数且不越过源/目标缓冲末尾（否则返回 `InvalidArgument`/`ValidationFailed`）。
2. `Enqueue` 仅允许在 `Recording` 状态的 `CommandList` 上且在 RenderPass 外调用（`out == nullptr` 返回 `InvalidArgument`，状态不合法或 RenderPass 内返回 `InvalidState`/`ValidationFailed`；手动屏障模式下由调用者显式确保源纹理/源缓冲处于 `CopySrc`、目标缓冲处于 `CopyDst`）；`Enqueue` 只录制命令，不保证数据可用；其返回的 ticket 在 `Register` 之前 `ready` 无效，纹理路径按 `GetFormatInfo` 填写跨距字段，缓冲路径填写 `size = stagingSize = srcSize`、`rowPitch = 0`、`extent = {0, 0, 1}`。必须 `Submit` 后 `Register`（只写 `ready`，不得覆写其余字段），再 `WaitFor`。
3. `WaitFor` 在 `Device::IsTokenComplete(ticket.ready)` 为 false 时不得读取内存：`timeoutNs == 0` 返回 `NotReady`，`timeoutNs > 0` 等待至完成或超时（超时返回 `Timeout`）；`ticket.ready` 无效返回 `InvalidArgument`。
4. 回读不得阻塞渲染主线程；上层应使用帧延迟（N 帧前的回读结果）避免 stall。
5. 同一 staging buffer 在 ticket 完成前不得复用或销毁；Debug 层校验重叠使用。
6. 缓冲回读支持两种方式：（a）通过 `ReadbackManager::Enqueue` 传入 `srcBuffer`/`srcOffset`/`srcSize` 自动录制 `CopyBuffer` 并填充 `ticket`（推荐）；（b）手动调用 `CommandList::CopyBuffer` 拷入 Readback 缓冲并由调用者填写 `ticket.stagingBuffer`、`ticket.bufferOffset` 与 `ticket.size`（紧密布局时 `rowPitch=0`、`stagingSize=size`、`extent={0,0,1}`，避免大缓冲回读时 `uint64_t` 截断为 `uint32_t`），提交后均用 `Register` 登记该提交的 token。纹理回读：`Enqueue` 后提交，再用同一提交的 token `Register`。`Register` 不等待、不隐式提交；令实际占用字节数 `actualStagingBytes = (ticket.rowPitch == 0 ? ticket.size : ticket.stagingSize)`，若 `ready` 无效或非 `Queue::Submit` 签发的队列提交 token（如 SwapChain `imageReady` 凭据）、`ticket.size == 0`、`ticket.stagingBuffer` 无效、`ticket.bufferOffset + actualStagingBytes` 越过缓冲末尾、`ticket.ready` 已有效，或 `rowPitch > 0` 时 `tightRowBytes`/`rowCount`/`extent.depth` 缺失、`rowPitch < tightRowBytes`、`ticket.size != uint64_t(tightRowBytes) * rowCount * extent.depth`，或 `stagingSize` 不足以覆盖全部带跨距行（`(uint64_t(rowCount) * extent.depth - 1) * rowPitch + tightRowBytes`），均返回 `InvalidArgument`。
7. `WaitFor` 必须从 `ticket.stagingBuffer` 的 `ticket.bufferOffset` 起读取实际跨距字节数（`rowPitch == 0` 时为 `ticket.size`，否则为 `ticket.stagingSize`），并按 `rowPitch`、`tightRowBytes`、`rowCount` 与 `extent.depth` 逐行去跨距拷贝，输出到 `out` 的字节数为 `ReadbackTicket.size`；`out.size() < size` 返回 `InvalidArgument`，不得部分写入。
8. `ReadbackDesc.bufferOffset` 须同时满足 `GetFormatInfo(format, aspect).bytesPerBlock` 与 `Caps.minBufferCopyOffsetAlignment` 对齐（深度/模板格式同时须满足 4 字节对齐）；`ReadbackDesc.rowPitch != 0` 时须覆盖单行且同时满足 `bytesPerBlock` 与 `Caps.minBufferCopyRowPitchAlignment` 对齐（不满足返回 `InvalidArgument`），且其值必须与 `ReadbackTicket.rowPitch` 一致；`ReadbackDesc.rowPitch == 0` 时由 `Enqueue` 按 `Caps.minBufferCopyRowPitchAlignment` 与 `bytesPerBlock` 自动计算实际跨距写入 `ticket.rowPitch`（若两者均允许紧密排列则为 0），`WaitFor` 始终按 `ticket.rowPitch` 去跨距读取；若出现字段不一致属内部错误，`WaitFor` 返回 `InvalidArgument` 而非读出错行。
9. `aspect == DepthOnly/StencilOnly` 时源格式必须包含对应平面；非深度模板格式只能为 `All`；组合深度/模板格式（`depth && stencil`）禁止使用 `All`（必须拆分为 `DepthOnly`/`StencilOnly` 分别回读），单平面深度格式（`D16Unorm`/`D32Float`）的 `All` 等价于 `DepthOnly`；违反均返回 `InvalidArgument`。回读深度模板时单纹素字节数与 `rowPitch` 硬性对齐要求由 `GetFormatInfo(format, aspect)` 推导。

### 5.7 绑定模型

```cpp
enum class BindingType : uint32_t {
    UniformBuffer,
    ReadOnlyStorageBuffer,
    StorageBuffer,
    SampledTexture,
    StorageTexture,
    Sampler,
    CombinedTextureSampler,
    BindlessTable,        // 整个 BindlessHeap 作为一个绑定，arrayCount 必须为 0
    AccelerationStructure,// TLAS 绑定（着色器中用于 ray query / trace）
};

struct BindingLayoutItem {
    uint32_t binding = 0;
    BindingType type = BindingType::UniformBuffer;
    uint32_t arrayCount = 1;      // 固定数组长度；仅 BindlessTable 允许为 0（表示整堆），其他类型为 0 返回 InvalidArgument
    ShaderStageFlags stageMask = ShaderStageFlags::None; // 见 5.1；None 表示全阶段可见（受限绑定类型除外，见 5.7 末）
    bool immutableSampler = false;
    Handle<Sampler> sampler;      // immutableSampler 为 true 时由布局固定
};

struct BindingLayoutDesc {
    std::span<const BindingLayoutItem> items;
    const char* debugName = nullptr;
};

struct BindingItem {
    uint32_t binding = 0;
    uint32_t arrayElement = 0;

    Handle<Buffer> buffer;            // Uniform/Storage 缓冲
    Handle<BufferView> bufferView;    // 类型化/结构化视图，优先于 buffer
    Handle<TextureView> textureView;  // 纹理类绑定
    Handle<Sampler> sampler;          // 独立采样器 / Combined 绑定
    Handle<AccelerationStructure> accelerationStructure; // TLAS 绑定

    uint64_t offset = 0;              // 无 bufferView 时的字节偏移
    uint64_t size = 0;                // 0 表示到末尾
};

struct BindingSetDesc {
    Handle<BindingLayout> layout;
    std::span<const BindingItem> items;
    const char* debugName = nullptr;
};
```

规则：

- `BindingSet` 创建后不可变。
- `BindingItem.bufferView` 仅允许用于 `ReadOnlyStorageBuffer`/`StorageBuffer`（`UniformBuffer` 设置 `bufferView` 返回 `InvalidArgument`），有效时忽略 `buffer`；必需字段由布局类型决定，全部缺失返回 `InvalidArgument`。目标资源用途必须与 `BindingType` 匹配：`UniformBuffer` 需 `BufferUsage::Uniform`，`ReadOnlyStorageBuffer`/`StorageBuffer` 需 `BufferUsage::Storage`（且可写 `StorageBuffer` 禁止绑定 `MemoryType::Upload` 缓冲），`SampledTexture`/`CombinedTextureSampler` 需 `TextureUsage::Sampled`，`StorageTexture` 需源纹理声明 `TextureUsage::Storage`、视图类型不得为 `Cube`/`CubeArray`（对 `Cube` 纹理须使用 `Texture2D`/`Texture2DArray` 视图）、视图格式满足 `Has(QueryFormatSupport(viewFormat), FormatSupport::Storage)`（禁止将 sRGB 等不支持 Storage 的重解释视图用于存储纹理）且视图解析后满足 `mipCount == 1`、源纹理 `sampleCount == 1`（不满足返回 `InvalidArgument`/`ValidationFailed`）；用途不匹配返回 `ValidationFailed`。
- 布局不匹配在 `CreateBindingSet` 阶段返回 `ValidationFailed`；`SetBindingSet` 再次快速校验。
- `BindingLayout` 生命周期由 Device 管理；销毁前必须确保无 BindingSet/Pipeline 引用，Debug 层校验。
- 每个 `BindingLayout` 对应一个 set 槽位；set 序号由 `PipelineLayoutDesc.bindingLayouts` 中的顺序决定。`BindingLayoutItem::stageMask` 为 `ShaderStageFlags::None`（全阶段可见）或 `ShaderStageFlags::AllGraphics`（含 `Task | Mesh`）时，后端在 `CreateBindingLayout` 内按当前 `Caps` 自动过滤未启用的阶段位（避免 Vulkan 验证层报错）；若调用者显式单独指定未启用的阶段位（如 `Caps.meshShader == false` 时显式传入 `ShaderStageFlags::Mesh`），则返回 `Unsupported`。
- `arrayCount > 1` 时，`BindingItem.arrayElement` 必须小于 `arrayCount`（越界返回 `InvalidArgument`）；所有元素均须在 `BindingSetDesc.items` 中提供对应项，未绑定元素在 `CreateBindingSet` 返回 `ValidationFailed`。
- `CombinedTextureSampler` 必须同时提供 `textureView` 与 `sampler`；`immutableSampler=true` 仅允许用于 `BindingType::Sampler` 与 `BindingType::CombinedTextureSampler` 且 `BindingLayoutItem.sampler` 必须有效（否则 `CreateBindingLayout` 返回 `InvalidArgument`），启用时忽略 `BindingItem.sampler`，且该 `Sampler` 在引用它的 `BindingLayout` 销毁前不得被销毁（Debug 层报 `ValidationFailed`）。
- `BindingLayoutDesc` 展开后的总绑定槽位数（每个 `BindlessTable` 按 4 个槽位计，其余每项按 1 计）不得超过 `Caps.maxBindingsPerSet`（`kUnlimited` 表示不限制），超出返回 `Unsupported`。
- `BindingItem` 直接绑定 `Buffer`（无 `bufferView`）时，须满足 `offset < buffer.size`，解析后的 `size`（为 0 时取 `buffer.size - offset`）须满足 `size > 0`、`offset + size <= buffer.size` 且 `offset` 为 `Caps.minUniformBufferOffsetAlignment`/`minStorageBufferOffsetAlignment` 的倍数（按绑定类型），且 `ReadOnlyStorageBuffer`/`StorageBuffer` 的解析后 `size` 须为 4 字节倍数（满足 D3D12 Raw Buffer 视图元素对齐，不满足均返回 `InvalidArgument`），可见范围 `size` 不超过 `Caps.maxUniformBufferRange`/`maxStorageBufferRange`（`kUnlimited` 表示不限制，超出返回 `Unsupported`）；对于 `UniformBuffer`，逻辑 `size` 无需手动按 256 字节补齐，D3D12 后端在创建 CBV 时将 `SizeInBytes` 向上对齐至 `Caps.minUniformBufferOffsetAlignment`（底层缓冲分配已按 5.10 向上对齐，不会越界）。
- `BindingLayoutDesc.items` 内 `binding` 不得重复（重复返回 `InvalidArgument`）；`BindingSetDesc.items` 内 `(binding, arrayElement)` 组合不得重复（重复返回 `InvalidArgument`）；普通 `BindingLayout` 的全部 `(binding, 0 .. arrayCount-1)` 槽位与 `BindingSetDesc.items` 必须一一对应，缺失或多余项均返回 `ValidationFailed`。
- 当前版本不支持运行时修改绑定集；需要频繁变化时按帧创建并池化（见 4.8）。
- `BindingType::BindlessTable` 时 `arrayCount` 必须为 0，且必须独占专用 `BindingLayout`（禁止与普通绑定混放于同一 `BindingLayout`，否则 `CreateBindingLayout` 返回 `InvalidArgument`；对该布局调用 `CreateBindingSet` 返回 `InvalidArgument`），实际资源仅由 `CommandList::SetBindlessHeap(setSlot, bindingBase, heap)` 绑定（见 5.14）。每个 `BindlessTable` 占用从 `binding` 开始的 **4 个连续槽位** `[binding, binding+3]`，`maxBindingsPerSet` 按 4 个槽位计入；`SetBindlessHeap` 的 `bindingBase` 为基址。管线含该绑定时未设置对应堆即绘制，返回 `ValidationFailed`。同一管线可绑定多个 Bindless 堆，但每个专用 Bindless `BindingLayout` 仅允许包含一个 `BindlessTable`（多堆须位于不同 `setSlot`，避免 Vulkan 传统 `VkDescriptorSet` 下同一 set 无法直接绑定多个独立堆的实现障碍），且每个 `(setSlot, bindingBase)` 只能对应一个堆。
- `BindingType::AccelerationStructure` 只能绑定 TLAS；绑定 BLAS 返回 `InvalidArgument`。TLAS 必须在引用它的绘制/分发执行前已有前置构建（同队列顺序/屏障或跨队列 `waitTokens` 保证），录制/提交期由 Debug 层校验，否则 `ValidationFailed`。创建含该绑定的布局要求 `Caps.rayTracing=true || Caps.rayQuery=true`（否则返回 `Unsupported`）；其 `stageMask` 不得为 `None`，只能取 `AllRayTracing | Compute` 的非空子集（即仅允许光追各阶段和/或 `Compute`，传入其他阶段或 `None` 在 `CreateBindingLayout` 返回 `ValidationFailed`）；含 `AllRayTracing` 阶段时要求 `Caps.rayTracing=true`，含 `Compute` 时要求 `Caps.rayQuery=true`（不支持均返回 `Unsupported`）。
- 非 `BindlessTable` 绑定仍走 BindingSet 路径；禁止用 Bindless 替换所有绑定（避免丢失早期校验）。

### 5.8 Shader、PipelineLayout 与 Pipeline

```cpp
// ShaderStage / ShaderStageFlags / ShaderLanguage 定义见 5.1：stage 为单值，stageMask 为位掩码

struct ShaderDesc {
    ShaderStage stage = ShaderStage::Vertex;
    ShaderLanguage language = ShaderLanguage::Unknown; // 必须显式填写且等于 Caps.shaderLanguage；Unknown 返回 InvalidArgument
    std::span<const std::byte> bytecode;
    const char* entryPoint = "main";
    const char* debugName = nullptr;
};

struct ShaderResourceBinding {
    uint32_t set = 0;                                // 对应 PipelineLayoutDesc.bindingLayouts 下标
    uint32_t binding = 0;
    BindingType type = BindingType::UniformBuffer;
    uint32_t arrayCount = 1;
    ShaderStageFlags stageMask = ShaderStageFlags::None;
};

struct ShaderVertexInput {
    uint32_t location = 0;
    Format format = Format::Undefined;
};

struct ShaderReflection {
    std::span<const ShaderResourceBinding> resources;  // 引用 Shader 内部存储
    std::span<const ShaderVertexInput> vertexInputs;   // 用于校验 VertexInputLayout
    uint32_t pushConstantSize = 0;
    uint32_t workgroupSize[3] = {0, 0, 0};              // Compute/Task/Mesh 有效；0 表示未声明
};

struct PipelineLayoutDesc {
    std::span<const Handle<BindingLayout>> bindingLayouts; // 顺序即 set 序号
    uint32_t pushConstantSize = 0;                          // 必须 <= Caps.maxPushConstantSize
    const char* debugName = nullptr;
};

enum class PipelineType : uint32_t { Graphics, Compute, Mesh };
enum class PipelineStatus : uint32_t { Compiling, Ready, Failed, Invalid };

struct PipelineDesc {
    PipelineType type = PipelineType::Graphics;

    Handle<Shader> vertexShader;
    Handle<Shader> fragmentShader;
    Handle<Shader> computeShader;
    Handle<Shader> meshShader;      // PipelineType::Mesh 必填
    Handle<Shader> taskShader;      // 可选；要求 Caps.taskShader
    Handle<PipelineLayout> layout;

    // Graphics
    VertexInputLayout vertexInput;
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
    RasterizerState rasterizer;
    DepthStencilState depthStencil;
    BlendState blend;
    std::span<const Format> renderTargetFormats;
    Format depthFormat = Format::Undefined;
    uint32_t sampleCount = 1;

    const char* debugName = nullptr;
};
```

规则：

- `Shader` 创建时做基础校验（stage 与字节码匹配、入口点存在、`language != Unknown` 且 `language == Caps.shaderLanguage`），真正的管线编译在 `CreatePipeline` 完成；失败返回 `ShaderCompileFailed`（`Unknown` 返回 `InvalidArgument`，语言不匹配返回 `Unsupported`）并附编译日志。
- `VertexInputLayout`、`RasterizerState`、`DepthStencilState`、`BlendState`、`PrimitiveTopology` 的定义见 5.10。
- 仅 `PipelineType::Graphics` 管线在 `CreatePipeline` 时用 `ShaderReflection::vertexInputs` 校验 `VertexInputLayout`（Compute 与 Mesh 管线均忽略 `VertexInputLayout`）：管线用到的 location 必须存在且格式兼容；多余属性允许但 Debug 层告警。
- `VertexInputLayout.bindings` 中每个 `stride` 必须 `> 0`（为 0 返回 `InvalidArgument`，消除 Metal 顶点布局禁 0 步长冲突）且 `<= Caps.maxVertexInputStride`（超出返回 `Unsupported`），`bindings.size()` 不得超过 `Caps.maxVertexBuffers`（超出返回 `Unsupported`）；`bindings` 的 `binding` 槽位号不可重复且 `< Caps.maxVertexBuffers`，`attributes` 的 `location` 不可重复且引用的 `binding` 必须存在于 `bindings` 中，`attributes` 的 `format` 必须是非压缩、非深度/模板、非 sRGB 的有效格式（`!compressed && !depth && !stencil && !srgb && bytesPerBlock > 0`），且须满足 `offset + GetFormatInfo(format).bytesPerBlock <= stride`（不满足返回 `InvalidArgument`）；若该格式不受当前后端顶点输入硬件支持（如 D3D12/Metal 下的 `BGRA8Unorm`），返回 `Unsupported`；若任意 `VertexBinding` 设置 `perInstance=true`，`instanceStepRate` 必须 `>= 1`（为 0 返回 `InvalidArgument`），且当 `instanceStepRate != 1` 时要求 `Caps.vertexAttributeDivisor=true`（不支持返回 `Unsupported`）。
- `PipelineType::Compute` 要求 `Caps.computeShader=true`（否则返回 `Unsupported`），Compute 管线的 `workgroupSize` 逐分量必须满足 `<= Caps.maxComputeWorkgroupSize`（超限返回 `Unsupported`）；`Dispatch` 的组数乘积溢出返回 `InvalidArgument`。
- `PipelineType::Mesh` 要求 `Caps.meshShader=true`；`meshShader` 必须为 `ShaderStage::Mesh`，`taskShader`（若有）必须为 `ShaderStage::Task` 且要求 `Caps.taskShader=true`。Mesh 管线必须为空 `vertexShader`，`VertexInputLayout` 与 `topology`（图元拓扑由 Mesh 着色器声明）均被忽略；违反返回 `InvalidArgument`/`Unsupported`。
- `PipelineDesc` 必须满足各 `type` 的着色器必填与阶段匹配约束：`Graphics` 必须提供 `ShaderStage::Vertex` 的 `vertexShader`，`fragmentShader` 非空时须为 `ShaderStage::Fragment`（有颜色附件时必填，纯深度 Pass 即 `renderTargetFormats` 为空且 `depthFormat != Undefined` 时允许为空）；`Compute` 必须提供 `ShaderStage::Compute` 的 `computeShader`；且与 `type` 无关的着色器句柄必须为空（Graphics 不得设置 `computeShader`/`meshShader`/`taskShader`；Compute 不得设置 `vertexShader`/`fragmentShader`/`meshShader`/`taskShader`；Mesh 不得设置 `vertexShader`/`computeShader`）；违反均返回 `InvalidArgument`，禁止静默忽略。
- Mesh 管线仍需要 `fragmentShader`（或深度/无颜色输出时可为空，按 `renderTargetFormats` 判定）；Mesh/Task 着色器的 `workgroupSize` 须逐分量不超过 `Caps.maxMeshWorkgroupSize[0..2]`，网格输出的顶点/图元上限由着色器声明与 `Caps.maxMeshOutputVertices`/`maxMeshOutputPrimitives` 校验（超限统一返回 `Unsupported`）。
- `GetReflection(Handle<Shader>)` 返回的指针在 Shader 存活期内有效，句柄无效时返回 `nullptr`；其中 `std::span` 指向 RHI 内部存储，不得长期保存。
- `PipelineLayoutDesc.bindingLayouts.size()` 不得超过 `Caps.maxBindingSets`，且着色器反射（`ShaderReflection`）引用的全部 `set` 索引必须落在 `PipelineDesc.layout` 的 `bindingLayouts` 范围内；`pushConstantSize` 必须为 4 字节倍数（否则 `InvalidArgument`），超过 `Caps.maxPushConstantSize` 返回 `Unsupported`。
- Graphics/Mesh 管线创建时校验：`renderTargetFormats` 与 `depthFormat` 不得同时为空/`Undefined`（否则返回 `InvalidArgument`），`renderTargetFormats.size()` 不得超过 `Caps.maxColorAttachments`（超出返回 `Unsupported`），每个颜色格式必须支持 `FormatSupport::ColorAttachment`，非 `Undefined` 的 `depthFormat` 必须支持 `FormatSupport::DepthStencil`（不支持返回 `Unsupported`）；当 `depthFormat == Format::Undefined` 时 `depthStencil.depthTest`/`depthWrite`/`stencilEnable` 必须全为 `false`，且当 `depthFormat` 不含模板平面（`!GetFormatInfo(depthFormat).stencil`）时 `depthStencil.stencilEnable` 必须为 `false`（违反返回 `InvalidArgument`）；`sampleCount` 必须为 2 的幂（为 0 或非 2 的幂返回 `InvalidArgument`）且对应位在 `Caps.supportedSampleCounts` 中（不支持返回 `Unsupported`）。
- `Pipeline` 创建成本高：Device 内部按 `PipelineDesc` 规范化后做哈希缓存（`debugName` 不参与），命中时复用底层对象。
- 异步编译：`CreatePipelineAsync` 返回 `Compiling` 句柄；`CreatePipeline` 保持同步阻塞语义，遇到相同描述的编译中条目时等待完成。状态迁移为 `Compiling → Ready | Failed`，`Failed` 需 `Destroy` 后重试。
- `Compiling` 的 Pipeline 不得 `SetPipeline`；`GetPipelineStatus` 对无效句柄返回 `Invalid`，对已销毁句柄返回 `Invalid`。
- 后端惰性编译（如 Metal pipeline state）必须对渲染器透明：由 RHI 在后台线程驱动，不得把后端状态机暴露给渲染器。
- `PipelineLayout`、`BindingLayout`、`Shader` 在仍有 Pipeline 引用时销毁属使用错误，Debug 层报 `ValidationFailed`。

### 5.9 SwapChain

```cpp
struct AcquireResult {
    uint32_t imageIndex = 0;
    // 图像可写的完成凭据，由 SwapChain 内部时间线表达；只能放入 SubmitDesc::waitTokens
    SubmissionToken imageReady;
};

// 呈现模式；Fifo 为所有后端必须支持的模式
enum class PresentMode : uint32_t { Fifo, Mailbox, Immediate };

struct SwapChainDesc {
    void* nativeSurface = nullptr;  // 平台层创建的原生表面句柄（Null 后端可为空）
    uint32_t width = 1280;
    uint32_t height = 720;
    uint32_t imageCount = 2;
    Format format = Format::BGRA8Unorm;
    PresentMode presentMode = PresentMode::Fifo;
    TextureUsage extraUsage = TextureUsage::None;
    bool ownsSurface = false;  // true 时随 SwapChain 销毁自动释放传入的原生表面
    const char* debugName = nullptr;
};

class SwapChain {
public:
    // 获取下一张可写图像；timeoutNs==0 表示非阻塞，超时返回 Timeout
    // 成功时 out.imageReady.IsValid() 为 true（后端无时间线时由交换链内部模拟）
    [[nodiscard]] virtual Result AcquireNextImage(AcquireResult& out, uint64_t timeoutNs = 0) = 0;
    [[nodiscard]] virtual Result Present(Queue& queue, uint32_t imageIndex,
                                         const SubmissionToken& renderComplete) = 0;
    [[nodiscard]] virtual Result Resize(uint32_t width, uint32_t height) = 0;

    virtual Format GetFormat() const = 0;
    virtual Extent2D GetExtent() const = 0;
    virtual uint32_t GetImageCount() const = 0;
    virtual Handle<Texture> GetImage(uint32_t index) const = 0;
    virtual Handle<TextureView> GetImageView(uint32_t index) const = 0;
    virtual Handle<SwapChain> GetHandle() const = 0;   // 仅用于 Device::GetSwapChain、Device::Destroy 与调试

    [[nodiscard]] virtual Result SetPresentMode(PresentMode) = 0; // 不支持的模式返回 Unsupported
    virtual PresentMode GetPresentMode() const = 0;
};
```

规则：

- SwapChain 由各后端通过 `Device::CreateSwapChain` 创建并由 `Device` 拥有（平台层仅提供 `nativeSurface`）；渲染器只持有 `Handle<SwapChain>`，需要 `SwapChain*` 时必须经 `Device::GetSwapChain(handle)` 获取且不得跨帧保存，不得 delete 原生对象。
- `AcquireNextImage` 返回的图像在下一次 `Present` 前由调用者独占写权限；未 `Present` 不得再次获取同一图像。`timeoutNs == 0` 为非阻塞，未就绪或超时均统一返回 `Timeout`（Vulkan 下 `VK_NOT_READY` 与 `VK_TIMEOUT` 均映射为 `Timeout`，且失败时不得提前推进内部获取信号量游标）；常规 FIFO 渲染循环应传入有限阻塞超时（如 `1s`，见 4.4），避免在显示队列满时触发无意义的非阻塞失败；返回 `SwapChainOutOfDate` 时先 `Resize` 再重新获取。
- `AcquireResult.imageReady` 必须作为该帧首次提交的 `waitTokens` 元素；token 归 SwapChain 所有，调用者不得手工构造或伪造，也不得保存超过本帧。
- `imageReady` 由 SwapChain 内部使用 Device 保留的 `queueId`（不等于任何 `Queue` 的 id）签发，作为**一次性提交等待凭据**（对齐 Vulkan 二元信号量一次性消费语义）：仅允许作为该帧首次渲染提交的 `SubmitDesc::waitTokens` 元素消费一次（若该次 `Queue::Submit` 在提交期校验失败并回滚，不得标记为已消费，允许修正后重试），禁止重复放入多次提交（返回 `InvalidState`）、禁止传入 `Device::WaitForToken`（返回 `InvalidArgument`），`Device::IsTokenComplete` 对其一律返回 `false`；渲染器不得假设其 `queueId` 对应某个 `Queue`，也不得用它比较时间线或查找 `Fence`。
- `Present` 的 `renderComplete` 必须来自渲染该图像的 `Queue::Submit` 队列提交 token（传入无效 token 或 `imageReady` 凭据返回 `InvalidArgument`）；`AcquireNextImage` 签发的 `imageReady` 在 `Queue::Submit` 时消费并转换为平台二元信号量等待，`Present` 内部仅将 `renderComplete` 转换为平台二元信号量供呈现等待，RHI 层不暴露二元信号量。
- `Present` 只允许在平台适配层为该 SwapChain 绑定的队列（通常为 Graphics）上调用；队列可呈现性由 `AdapterInfo.supportsPresent` 与平台层创建结果决定，RHI 不新增 Caps 队列能力位。提交给 `Present` 的渲染命令列表在 `End()` 前必须已调用 `PrepareForPresent(swapChain, imageIndex)`（自动模式插入 `→ Present` 转换，手动模式由调用者显式屏障保证图像处于 `Present` 状态）；`Present` 本身不执行隐式布局转换，返回后图像状态由 SwapChain 内部管理。`Present` 也可能返回 `SwapChainOutOfDate`，处理路径与 `AcquireNextImage` 相同。
- `Present` 必须传入渲染完成的 `renderComplete` token；呈现侧等待该 token 后才会消费图像。不得依赖"提交顺序恰好正确"的隐式假设。
- `Resize` 只允许在帧边界调用；内部等待该 SwapChain 所有在飞呈现完成，成功后旧 `GetImage`/`GetImageView` 句柄立即失效。禁止在有未 `Present` 图像的帧中途调用。
- `GetImage`/`GetImageView` 返回的对象由 SwapChain 拥有，不得 `Destroy`；`Resize` 后全部失效。渲染目标绑定使用 `GetImageView`，其格式/尺寸以 `GetFormat/GetExtent` 为准。SwapChain 图像默认仅保证声明 `TextureUsage::ColorAttachment | TextureUsage::Present`（若需 `CopyDst`/`Storage` 等附加用途须由平台层创建配置显式启用并通过 `GetTextureInfo` 校验）。手动屏障模式下，每次 `AcquireNextImage` 返回后该图像的统一逻辑初始状态约定为 `ResourceState::Undefined`（不保留上一帧内容；后端在内部吸收 Vulkan 首次 `UNDEFINED`/后续 `PRESENT_SRC_KHR` 与 D3D12 `PRESENT` 的原生布局差异）。
- `AcquireNextImage` 与 `Present` 的底层二元信号量由平台适配层在内部创建/复用/回收；RHI 接口只暴露时间线 token，调用者不得持有二元信号量。Vulkan 平台层在创建/重建交换链时必须查询 `SurfaceFormats` 与 `SurfaceCapabilities`：优先匹配请求格式，不支持时回退至表面实际支持的颜色格式（如移动端常见的 `RGBA8Unorm`），并按 `currentTransform` 与 `supportedCompositeAlpha` 协商变换与透明混合模式；若 SwapChain 托管 `VkSurfaceKHR`（`ownsSurface=true`），析构时须严格保证先销毁 `VkSwapchainKHR`、再销毁 `VkSurfaceKHR`，且两者均早于 `VkInstance` 销毁（Q-157、Q-158）。
- `SetPresentMode` 必须在下一帧 `AcquireNextImage` 前调用；`Fifo` 必须始终可用，`Mailbox`/`Immediate` 不支持时返回 `Unsupported`，禁止静默降级。
- `Resize(0,0)` 表示最小化，允许返回 `Ok` 且不重建底层交换链（此时 `GetExtent()` 返回 `{0, 0}`）；渲染器应跳过该帧的绘制与呈现，在下次非零 `Resize` 恢复前调用 `AcquireNextImage`/`Present` 返回 `SwapChainOutOfDate`；仅单维为 0（如 `Resize(0, 720)` 或 `Resize(1280, 0)`）返回 `InvalidArgument`。

### 5.10 资源描述

```cpp
struct BufferDesc {
    uint64_t size = 0;
    BufferUsage usage = BufferUsage::None;
    MemoryType memory = MemoryType::GpuOnly;
    ResourceState initialState = ResourceState::Undefined;
    SharingMode sharing = SharingMode::Exclusive;
    uint32_t structuredStride = 0;       // 0 表示原始字节缓冲
    const char* debugName = nullptr;
};

struct BufferViewDesc {
    Handle<Buffer> buffer;
    uint64_t offset = 0;
    uint64_t size = 0;                   // 0 表示到末尾
    Format format = Format::Undefined;   // 纹素缓冲格式；与 stride 二选一
    uint32_t stride = 0;                 // 结构化缓冲元素步长；与 format 二选一
    const char* debugName = nullptr;
};

struct TextureDesc {
    TextureType type = TextureType::Texture2D;
    Format format = Format::Undefined;
    Extent3D extent;
    uint32_t mipLevels = 1;
    uint32_t arrayLayers = 1;
    uint32_t sampleCount = 1;          // 必须为 2 的幂，且 Caps.supportedSampleCounts 对应位已置位
    MemoryType memory = MemoryType::GpuOnly; // 当前版本纹理仅支持 GpuOnly；其他值 CreateTexture 返回 Unsupported
    TextureUsage usage = TextureUsage::None;
    ResourceState initialState = ResourceState::Undefined;
    SharingMode sharing = SharingMode::Exclusive;
    // 允许创建的视图格式白名单；为空表示仅允许同格式视图
    std::span<const Format> allowedViewFormats;
    const char* debugName = nullptr;
};

// TextureAspect 定义见 5.1；非深度模板格式只能为 All

struct TextureViewDesc {
    Handle<Texture> texture;
    TextureViewType viewType = TextureViewType::Texture2D; // 可与源不同（如 Texture2DArray/CubeArray 视图）
    Format format = Format::Undefined;             // Undefined 表示沿用源格式
    TextureAspect aspect = TextureAspect::All;     // DepthOnly/StencilOnly 需格式含对应平面
    uint32_t baseMip = 0;
    uint32_t mipCount = 0;                         // 0 表示剩余全部
    uint32_t baseArrayLayer = 0;
    uint32_t arrayLayerCount = 0;                  // 0 表示剩余全部
    const char* debugName = nullptr;
};

enum class Filter : uint32_t { Nearest, Linear };
enum class AddressMode : uint32_t { Repeat, Mirror, ClampToEdge, ClampToBorder, MirrorOnce };
enum class CompareOp : uint32_t { Never, Less, Equal, LessEqual, Greater, NotEqual,
                                  GreaterEqual, Always };

// 边界色：Custom 需 Caps.customBorderColor；不支持时返回 Unsupported（禁止静默映射）
enum class BorderColor : uint32_t { TransparentBlack, OpaqueBlack, OpaqueWhite, Custom };

struct SamplerDesc {
    Filter minFilter = Filter::Linear;
    Filter magFilter = Filter::Linear;
    Filter mipFilter = Filter::Linear;
    AddressMode addressU = AddressMode::Repeat;
    AddressMode addressV = AddressMode::Repeat;
    AddressMode addressW = AddressMode::Repeat;
    float mipLodBias = 0.0f;
    float minLod = 0.0f;
    float maxLod = 1000.0f;
    uint32_t maxAnisotropy = 1;          // 1 表示关闭各向异性
    CompareOp compare = CompareOp::Never;
    bool enableCompare = false;          // 阴影采样器
    BorderColor border = BorderColor::TransparentBlack; // ClampToBorder 时使用
    Color customBorderColor;             // 仅 border == Custom 时读取
    const char* debugName = nullptr;
};

enum class LoadOp : uint32_t { Load, Clear, DontCare };
enum class StoreOp : uint32_t { Store, DontCare };

struct RenderPassAttachment {
    Handle<TextureView> view;
    LoadOp loadOp = LoadOp::Clear;
    StoreOp storeOp = StoreOp::Store;
    ClearValue clear;
    // 仅深度/模板附件有效；true 表示只读深度（DepthRead），禁止深度写入
    bool readOnly = false;
    // 多采样解析目标；有效时 EndRenderPass 隐式解析（需 Caps.msaaResolve）
    Handle<TextureView> resolveView;
};

struct RenderPassDesc {
    std::span<const RenderPassAttachment> colorAttachments;
    RenderPassAttachment depthStencil;
    bool hasDepthStencil = false;
    Rect renderArea;                     // 0 尺寸表示整张附件
    const char* debugName = nullptr;
};

struct TextureSubresourceRange {
    uint32_t baseMip = 0;
    uint32_t mipCount = 0;          // 0 表示直至最后一个 mip
    uint32_t baseArrayLayer = 0;
    uint32_t arrayLayerCount = 0;   // 0 表示直至最后一层
};

struct BarrierDesc {
    Handle<Buffer> buffer;
    Handle<Texture> texture;
    Handle<AccelerationStructure> accelerationStructure; // 光追加速结构手动屏障
    TextureSubresourceRange range;
    ResourceState before = ResourceState::Undefined;
    ResourceState after = ResourceState::Undefined;

    // 跨队列转换时填写；同队列留空
    QueueType srcQueue = QueueType::Graphics;
    QueueType dstQueue = QueueType::Graphics;
    bool queueOwnershipTransfer = false;
};

struct CopyTextureDesc {
    Handle<Texture> dst;
    TextureSubresourceRange dstRange;    // 单 mip、单层（mipCount/arrayLayerCount 须显式置 1）
    Offset3D dstOffset;
    Handle<Texture> src;
    TextureSubresourceRange srcRange;    // 单 mip、单层（mipCount/arrayLayerCount 须显式置 1）
    Offset3D srcOffset;
    TextureAspect aspect = TextureAspect::All; // 深度/模板拷贝平面
    Extent3D extent;
};

struct CopyBufferTextureDesc {
    Handle<Buffer> buffer;
    uint64_t bufferOffset = 0;
    uint64_t rowPitch = 0;               // 0 表示紧密排列
    uint64_t slicePitch = 0;             // 3D 纹理每 Z 切片字节数；0 表示由 rowPitch * 行数推导
    Handle<Texture> texture;
    TextureSubresourceRange range;       // 单 mip、单层（mipCount/arrayLayerCount 须显式置 1）
    Offset3D textureOffset;
    TextureAspect aspect = TextureAspect::All; // 深度/模板拷贝平面
    Extent3D extent;
};

struct ResolveTextureDesc {
    Handle<Texture> dst;                 // sampleCount 必须为 1
    TextureSubresourceRange dstRange;    // 单 mip、单层（mipCount/arrayLayerCount 须显式置 1）
    Offset3D dstOffset;
    Handle<Texture> src;                 // sampleCount 必须 > 1
    TextureSubresourceRange srcRange;    // 单 mip、单层（mipCount/arrayLayerCount 须显式置 1）
    Offset3D srcOffset;
    TextureAspect aspect = TextureAspect::All; // 深度/模板解析平面
    Extent3D extent;
};

struct CommandListDesc {
    QueueType queueType = QueueType::Graphics;
    AutomaticBarrierMode automaticBarriers = AutomaticBarrierMode::Inherit; // Inherit 取 Device 默认
    bool enableDebugLabels = true;       // Release 下可关闭以省开销
    const char* debugName = nullptr;
    CommandListLevel level = CommandListLevel::Primary;
    const RenderPassInheritanceDesc* inheritance = nullptr; // Secondary 时必填
};
```

```cpp
enum class PrimitiveTopology : uint32_t {
    PointList, LineList, LineStrip, TriangleList, TriangleStrip,
};
enum class CullMode : uint32_t { None, Front, Back };
enum class FrontFace : uint32_t { CounterClockwise, Clockwise };
enum class BlendFactor : uint32_t {
    Zero, One, SrcColor, OneMinusSrcColor, SrcAlpha, OneMinusSrcAlpha,
    DstColor, OneMinusDstColor, DstAlpha, OneMinusDstAlpha,
    // 常量混合因子，取 SetBlendConstants 的值（默认 {0,0,0,0}）
    ConstantColor, OneMinusConstantColor, ConstantAlpha, OneMinusConstantAlpha,
    SrcAlphaSaturate,
};
enum class BlendOp : uint32_t { Add, Subtract, ReverseSubtract, Min, Max };
enum class StencilOp : uint32_t {
    Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert, IncrementWrap, DecrementWrap,
};

struct VertexBinding {
    uint32_t binding = 0;
    uint32_t stride = 0;           // 必须 > 0 且 <= Caps.maxVertexInputStride
    bool perInstance = false;
    uint32_t instanceStepRate = 1; // perInstance=true 时须 >= 1，!= 1 需 Caps.vertexAttributeDivisor
};

struct VertexAttribute {
    uint32_t location = 0;
    uint32_t binding = 0;
    Format format = Format::Undefined;
    uint32_t offset = 0;           // 与底层 32 位属性偏移对齐
};

struct VertexInputLayout {
    std::span<const VertexBinding> bindings;
    std::span<const VertexAttribute> attributes;
};

enum class PolygonMode : uint32_t { Fill, Line, Point };

struct RasterizerState {
    CullMode cullMode = CullMode::Back;
    FrontFace frontFace = FrontFace::CounterClockwise;
    PolygonMode polygonMode = PolygonMode::Fill;  // Line 需 Caps.wireframe，Point 需 Caps.pointFillMode
    bool depthClampEnable = false;                // 需 Caps.depthClamp；为 true 时关闭近/远平面深度裁剪并将深度钳制到 [0,1]
    bool scissorEnable = true;
    float depthBiasConstant = 0.0f;
    float depthBiasSlope = 0.0f;
    float lineWidth = 1.0f;                       // != 1.0f 需 Caps.wideLines
};

struct StencilFaceState {
    StencilOp failOp = StencilOp::Keep;
    StencilOp depthFailOp = StencilOp::Keep;
    StencilOp passOp = StencilOp::Keep;
    CompareOp compare = CompareOp::Always;
    uint8_t readMask = 0xFF;
    uint8_t writeMask = 0xFF;
};

struct DepthStencilState {
    bool depthTest = false;
    bool depthWrite = false;
    CompareOp depthCompare = CompareOp::Less;
    bool stencilEnable = false;
    StencilFaceState front;
    StencilFaceState back;
};

struct BlendTargetState {
    bool blendEnable = false;
    BlendFactor srcColor = BlendFactor::One;
    BlendFactor dstColor = BlendFactor::Zero;
    BlendOp colorOp = BlendOp::Add;
    BlendFactor srcAlpha = BlendFactor::One;
    BlendFactor dstAlpha = BlendFactor::Zero;
    BlendOp alphaOp = BlendOp::Add;
    uint8_t writeMask = 0x0F;
};

struct BlendState {
    std::span<const BlendTargetState> targets; // 为空时对所有 renderTargetFormats 使用默认状态（0 个附件即 0 个目标）
    bool alphaToCoverage = false;
    bool independentBlend = false;
};
```

约定：

- `TextureDesc.sampleCount` 必须为 2 的幂（为 0 或非 2 的幂返回 `InvalidArgument`）且对应位在 `Caps.supportedSampleCounts` 中（`1 == 1<<0`，不支持返回 `Unsupported`）；`sampleCount > 1` 时 `type` 必须是 `Texture2D`、`mipLevels == 1`、`format` 不得为压缩格式（`!GetFormatInfo(format).compressed`）且禁止声明 `TextureUsage::Storage`（D3D12/Metal 均禁止多采样 UAV/存储写入），否则 `InvalidArgument`。维度与 mip 合法性：所有纹理类型均须满足 `extent.width >= 1 && extent.height >= 1 && extent.depth >= 1 && arrayLayers >= 1`；`Texture1D` 须满足 `extent.height == 1 && extent.depth == 1 && sampleCount == 1`；`Texture2D` 须满足 `extent.depth == 1`；`Texture3D` 须满足 `arrayLayers == 1 && sampleCount == 1`，且禁止声明 `TextureUsage::ColorAttachment` 或 `TextureUsage::DepthStencil`（3D 纹理写入统一走 `TextureUsage::Storage` 路径，避免与 Vulkan 禁止 `VK_IMAGE_VIEW_TYPE_3D` 作为渲染附件的规范冲突）；`Cube` 须满足 `extent.width == extent.height && extent.depth == 1 && sampleCount == 1` 且 `arrayLayers` 为 6 的正整数倍；压缩格式（`GetFormatInfo(format).compressed == true`）禁止 `Texture1D`，且 mip 0 的 `extent.width`/`extent.height` 须为 `blockExtent.width`/`blockExtent.height` 的整数倍；`mipLevels` 须满足 `1 <= mipLevels <= floor(log2(max(width, height, depth))) + 1`，否则返回 `InvalidArgument`。
- `CreateBuffer` 要求 `size > 0`、`usage != BufferUsage::None`（否则 `InvalidArgument`）且 `size <= uint64_t(Caps.maxBufferSizeMB) * 1MB`（按 64 位计算；`kUnlimited` 表示不限制，超出返回 `Unsupported`）；声明 `BufferUsage::Uniform` 时，后端须将底层物理分配尺寸向上对齐至 `Caps.minUniformBufferOffsetAlignment`（以满足 D3D12 CBV 256 字节尺寸硬约束，`GetBufferInfo().size` 仍返回调用者请求的逻辑尺寸）；`MemoryType` 与 `BufferUsage` 必须兼容：`MemoryType::Upload` 禁止声明 `BufferUsage::CopyDst`，若声明 `BufferUsage::Storage` 则仅允许绑定为只读 `BindingType::ReadOnlyStorageBuffer`（禁止绑定为可写 `BindingType::StorageBuffer` 或进入 `StorageWrite`/`StorageReadWrite` 状态，违反返回 `ValidationFailed`）；`MemoryType::Readback` 仅允许声明 `BufferUsage::CopyDst`；创建期违反返回 `InvalidArgument`。`CreateTexture` 要求 `format != Format::Undefined`、`usage != TextureUsage::None` 且禁止声明 `TextureUsage::Present`（`Present` 仅限 SwapChain 图像，违反返回 `InvalidArgument`），`usage` 中声明的各项用途（`Sampled`/`Storage`/`ColorAttachment`/`DepthStencil`/`CopySrc`/`CopyDst`）必须被 `QueryFormatSupport(format)` 支持（不支持返回 `Unsupported`），且 `extent`（`Texture1D`/`Texture2D`/`Cube` 按 `Caps.maxTexture2DDimension` 校验，`Texture3D` 按 `Caps.maxTexture3DDimension` 校验）与 `arrayLayers` 必须分别不超过对应上限与 `Caps.maxTextureArrayLayers`（`kUnlimited` 表示不限制），超出返回 `Unsupported`。新建资源的 `BufferDesc.initialState` 与 `TextureDesc.initialState` 仅允许 `ResourceState::Undefined` 或 `ResourceState::Common`（其余值返回 `InvalidArgument`，`CreateBuffer`/`CreateTexture` 不得隐式提交队列命令；仅 `NativeTextureImportDesc.initialState` 允许声明外部已处状态）。
- `TextureDesc.memory` 当前仅允许 `GpuOnly`，其他值返回 `Unsupported`；CPU 可见数据统一经 `MemoryType::Upload`/`Readback` 缓冲与 `UploadManager`/`ReadbackManager` 传输。
- `SamplerDesc` 要求 `minLod <= maxLod` 且 `maxAnisotropy >= 1`（否则返回 `InvalidArgument`），`maxAnisotropy` 必须 `<= Caps.maxSamplerAnisotropy`（`maxAnisotropy > 1` 而 `Caps.maxSamplerAnisotropy <= 1` 时返回 `Unsupported`）；后端不支持 `AddressMode::MirrorOnce` 时返回 `Unsupported`。
- 顶点属性使用 `location` 语义，由上层着色器编译器保证与反射一致。
- 默认值必须对应"可直接使用"的合理状态（`CullMode::Back`、`FrontFace::CounterClockwise`、深度测试关闭、混合关闭）。
- 光栅化状态中的后端差异项（`polygonMode` 需 `Caps.wireframe`/`pointFillMode`、`depthClampEnable` 需 `Caps.depthClamp`、`lineWidth != 1.0f` 需 `Caps.wideLines`）在字段中显式建模，不支持时返回 `Unsupported`，禁止静默忽略；`depthBiasConstant`/`depthBiasSlope` 为三大后端原生支持字段。
- `BlendState.targets` 为空时按 `PipelineDesc.renderTargetFormats.size()` 个默认值目标处理（纯深度 Pass 即 0 个目标）；若 `renderTargetFormats` 为空，`targets` 必须为空；当 `renderTargetFormats` 非空且 `targets` 非空时：若 `independentBlend=true`，数量必须等于 `renderTargetFormats.size()`；若 `independentBlend=false`，允许传 1 个目标广播至全部附件，或传与 `renderTargetFormats.size()` 等长且各元素相同的数组，否则返回 `InvalidArgument`。
- `BufferViewDesc` 要求源 `Buffer` 声明 `BufferUsage::Storage`（否则返回 `ValidationFailed`），且 `format` 与 `stride` 只能设置一个；同时设置或都不设置返回 `InvalidArgument`（原始字节缓冲直接绑定 `Buffer`，无需视图）。若源 `BufferDesc.structuredStride != 0` 且视图设置了 `stride`，两者必须相等。范围与对齐：须满足 `offset < buffer.size`，解析后的 `size`（为 0 时取 `buffer.size - offset`）须满足 `size > 0`、`offset + size <= buffer.size`、`offset` 为 `Caps.minStorageBufferOffsetAlignment` 倍数；结构化视图（`stride > 0`）的 `offset`/`size` 须为 `stride` 整数倍；纹素视图（`format != Undefined`）须为非压缩、非深度/模板、非 sRGB 的有效格式（`!compressed && !depth && !stencil && !srgb && bytesPerBlock > 0`），且 `offset`/`size` 须为 `GetFormatInfo(format).bytesPerBlock` 整数倍（任一不满足返回 `InvalidArgument`），同时该 `format` 必须受当前设备纹素缓冲硬件能力支持（用于可写 `StorageBuffer` 时须支持 `FormatSupport::Storage`，如 `RGB32*` 等在当前后端不支持作为纹素缓冲的格式返回 `Unsupported`）；且 `size` 不得超过 `Caps.maxStorageBufferRange`（`kUnlimited` 不限制，超出返回 `Unsupported`）。
- 声明 `BufferUsage::DeviceAddress` 要求 `Caps.bufferDeviceAddress=true`（不支持时 `CreateBuffer` 返回 `Unsupported`）；满足时 `GetBufferInfo(...).deviceAddress` 返回创建后稳定的 64 位 GPU 地址，未声明时为 0。地址只保证在该 Buffer 生命周期内有效，不得跨帧缓存到其他资源。
- `TextureSubresourceRange` 的 `mipCount == 0` / `arrayLayerCount == 0` 表示剩余全部；`CopyTextureDesc`、`CopyBufferTextureDesc`、`ResolveTextureDesc` 要求单子资源，必须显式传 1，传 0 返回 `InvalidArgument`。
- `TextureViewDesc` 的范围必须落在源资源的 mip/array 范围内；作为渲染附件（含 `resolveView`）、`ClearRenderTarget`/`ClearDepthStencil` 目标或 `StorageTexture`（含 `BindlessHeap::WriteStorageTexture`）的视图，解析后的 `mipCount` 必须等于 1，且视图类型不得为 `Cube`/`CubeArray`（`Cube`/`CubeArray` 视图仅用于着色器采样；对 `TextureType::Cube` 进行渲染目标写入、清屏或存储纹理读写时须创建 `Texture2D`/`Texture2DArray` 视图以兼容 D3D12 UAV/RTV/DSV 维度约束，`StorageTexture` 还要求源纹理 `sampleCount == 1`，不满足均返回 `InvalidArgument`）；`aspect != All` 时源格式必须包含对应平面，且该视图只能用于着色器采样（`SampledTexture`/`CombinedTextureSampler`/`BindlessHeap::WriteTexture`），不得作为渲染附件或 `ClearDepthStencil` 目标；组合深度/模板格式（`depth && stencil`）作为渲染附件时必须使用 `aspect == All`，而作为着色器采样视图（`SampledTexture`/`CombinedTextureSampler`/`BindlessHeap::WriteTexture`）时禁止使用 `aspect == All`（必须指定 `DepthOnly` 或 `StencilOnly`，否则返回 `InvalidArgument`）；非数组视图（`Texture1D`/`Texture2D`/`Texture3D`）解析后的 `arrayLayerCount` 必须等于 1；`Cube` 视图解析后的 `arrayLayerCount` 必须为 6；`CubeArray` 视图解析后的 `arrayLayerCount` 必须为 6 的正整数倍（以上传 0 时均按剩余层数校验）。类型兼容规则：`Texture1D` 仅允许 `Texture1D`/`Texture1DArray` 视图；`Texture2D` 仅允许 `Texture2D`/`Texture2DArray` 视图；`Texture3D` 仅允许 `Texture3D` 视图；`Cube` 允许 `Cube`/`CubeArray`/`Texture2D`/`Texture2DArray` 视图（跨 `Cube` 视图要求源纹理以 `TextureType::Cube` 创建），不兼容返回 `InvalidArgument`。
- `BarrierDesc` 必须且只能指定 `buffer`/`texture`/`accelerationStructure` 之一，且 `before`/`after` 须与目标资源类型匹配：指定 `accelerationStructure` 时忽略 `range`，仅允许 `Undefined`/`AccelerationStructureWrite`/`AccelerationStructureRead` 且 `queueOwnershipTransfer` 必须为 `false`（跨队列 AS 同步由 4.20 的 `waitTokens` 保证）；指定 `buffer` 时禁止纹理专属状态（`RenderTarget`/`DepthRead`/`DepthWrite`/`DepthReadWrite`/`ResolveSrc`/`ResolveDst`/`Present`）及 `AccelerationStructureWrite`/`AccelerationStructureRead`；指定 `texture` 时禁止缓冲专属状态（`VertexBuffer`/`IndexBuffer`/`ConstantBuffer`/`IndirectArgument`）及 `AccelerationStructureWrite`/`AccelerationStructureRead`（资源类型与状态不匹配返回 `InvalidArgument`）。同时 `before`/`after` 须与当前录制队列能力兼容：`QueueType::Copy` 队列仅允许 `Undefined`/`Common`/`CopySrc`/`CopyDst`，`QueueType::Compute` 队列禁止 `RenderTarget`/`DepthRead`/`DepthWrite`/`DepthReadWrite`/`ResolveSrc`/`ResolveDst`/`Present`/`VertexBuffer`/`IndexBuffer`（跨队列 `queueOwnershipTransfer` 除外，但仍须在对应端合法；违反队列状态权限返回 `Unsupported`）；`queueOwnershipTransfer=true` 时资源必须声明 `SharingMode::Exclusive`（`Concurrent` 资源不需要也不能做所有权转换），`srcQueue != dstQueue`、两端队列均存在，且录制该屏障的 `CommandList::queueType` 必须等于 `srcQueue`（Release 侧）或 `dstQueue`（Acquire 侧），否则返回 `InvalidArgument`；Release 与 Acquire 两侧的 `before`/`after`/`srcQueue`/`dstQueue`/`range` 必须一致并由 `waitTokens` 衔接，否则 Debug 层报 `ValidationFailed`。
- `TextureDesc.allowedViewFormats` 中的每一项均须与 `TextureDesc.format` 物理兼容（同块尺寸与同块字节数、同属非深度/非压缩或同压缩块族，且不为 `Undefined`，否则 `CreateTexture` 返回 `InvalidArgument`）；若物理兼容但当前后端不支持该跨家族格式重解释（如未启用 `RelaxedFormatCasting` 的 D3D12 驱动上的 `RGBA8Unorm` ↔ `R32Uint`），`CreateTexture` 返回 `Unsupported`；`TextureViewDesc.format` 与源格式不同时（格式重解释），目标格式必须出现在 `TextureDesc.allowedViewFormats` 中（否则 `CreateTextureView` 返回 `Unsupported`），且将视图绑定为渲染附件/采样/`StorageTexture` 时目标视图格式本身必须支持对应 `FormatSupport`；同格式视图不受此限制。
- `RenderPassAttachment.resolveView` 有效时，源 `view` 必须满足 `sampleCount > 1`，`resolveView` 的源纹理须声明对应附件用途（颜色解析须含 `TextureUsage::ColorAttachment`，深度/模板解析须含 `TextureUsage::DepthStencil`，否则 `ValidationFailed`），且 `resolveView` 必须与 `view` 格式完全相同、对应解析 mip 层尺寸一致、具有相同的 `arrayLayerCount`（且两者解析后均满足 `mipCount == 1`，不要求 `baseMip`/`baseArrayLayer` 数值相同）且 `sampleCount == 1`；不匹配返回 `InvalidArgument`。用于深度/模板附件时另需 `Caps.depthResolve=true`（否则返回 `Unsupported`），且源深度/模板附件 `view` 的源纹理还须声明 `TextureUsage::Sampled`（以满足 D3D12 着色器模拟 `Texture2DMS::Load` 的 SRV 创建约束，否则返回 `ValidationFailed`）。
- `RenderPassAttachment.readOnly=true` 仅允许深度/模板附件，其 `loadOp` 必须为 `LoadOp::Load`、`storeOp` 必须为 `StoreOp::Store`（禁止 `Clear`/`DontCare`）且 `resolveView` 必须为空（否则 `InvalidArgument`）；对应管线 `DepthStencilState.depthWrite` 必须为 `false`，`stencilEnable=true` 时亦不得执行模板写入（`writeMask == 0` 或全部 `StencilOp::Keep`）；颜色附件设置 `readOnly` 返回 `InvalidArgument`。组合深度/模板格式（如 `D24UnormS8Uint`/`D32FloatS8Uint`）在本版本中共用 `RenderPassAttachment` 的 `loadOp`/`storeOp`/`readOnly`，不支持深度与模板分离控制。
- `CopyTextureDesc`/`CopyBufferTextureDesc`/`ResolveTextureDesc` 的 `aspect` 非 `All` 时，源/目标格式必须包含对应深度/模板平面；非深度模板格式只能为 `All`；对 `CopyTextureDesc`（纹理↔纹理拷贝），组合深度/模板格式（`depth && stencil`）仅允许使用 `All`（与 Vulkan `vkCmdCopyImage` 约束一致）；对 `CopyBufferTextureDesc`（缓冲↔纹理拷贝），组合深度/模板格式（`depth && stencil`）禁止使用 `All`（必须按 `DepthOnly`/`StencilOnly` 分次拷贝），单平面深度格式的 `All` 等价于 `DepthOnly`；违反均返回 `InvalidArgument`；深度解析另需 `Caps.depthResolve=true`。
- `ResolveTextureDesc` 要求 `dst` 的 `TextureType` 为 `Texture2D` 或 `Cube`（禁止 `Texture1D`/`Texture3D`，否则 `InvalidArgument`），`src` 声明 `TextureUsage::CopySrc`、`dst` 声明 `TextureUsage::CopyDst`（深度/模板解析时 `src` 还须声明 `TextureUsage::Sampled | TextureUsage::DepthStencil`、`dst` 还须声明 `TextureUsage::DepthStencil`，以满足 Vulkan 空 RenderPass 与 D3D12 着色器模拟的视图创建约束，不满足返回 `ValidationFailed`），且 `src`/`dst` 必须格式完全相同（不同返回 `InvalidArgument`）且尺寸覆盖相同区域；深度解析要求 `Caps.depthResolve=true`（手动模式下调用者仍按 `ResolveSrc`/`ResolveDst` 转换，深度解析若由后端通过空 RenderPass/着色器模拟则在命令内部完成临时布局适配并在命令结束前恢复，不改变调用者视角状态）。跨后端默认解析模式约定：颜色多采样解析（含 `resolveView` 与 `ResolveTexture`）统一采用算术平均（Average），深度/模板多采样解析统一采用 `SampleZero`（取第 0 号样本），以保证三大后端及隐式/显式解析结果一致。

### 5.11 能力查询与后端特化

```cpp
enum class NativeTypeTag : uint32_t {
    VulkanInstance, VulkanPhysicalDevice, VulkanDevice, VulkanQueue,
    D3D12Device, D3D12CommandQueue, D3D12Fence,
    MetalDevice, MetalCommandQueue, MetalCommandBuffer,
    PlatformWindowHandle, PlatformDisplayHandle,
    // WrapNativeTexture 可导入的原生纹理对象
    VulkanImage, D3D12Resource, MetalTexture,
};

struct NativeHandle {
    NativeTypeTag type = NativeTypeTag::VulkanDevice;
    void* handle = nullptr;   // 具体类型由 tag 决定，由平台适配层转换
};

// 平台层原生纹理导入描述；所有权与同步必须显式声明
struct NativeTextureImportDesc {
    NativeHandle native;                 // tag 必须为平台层白名单中的纹理类型
    TextureType type = TextureType::Texture2D; // 必须显式匹配原生纹理维度类型
    Format format = Format::Undefined;   // 必须显式填写
    Extent3D extent;
    uint32_t mipLevels = 1;
    uint32_t arrayLayers = 1;
    uint32_t sampleCount = 1;
    TextureUsage usage = TextureUsage::Sampled;
    ResourceState initialState = ResourceState::Undefined;
    SharingMode sharing = SharingMode::Exclusive;
    bool transferOwnership = false;      // false：RHI 只解除引用，不销毁原生对象
    const char* debugName = nullptr;
};

// 方法声明见 5.2 的 Device 接口：GetNativeHandle / QueryExtension / WrapNativeTexture
```

使用示例：

```cpp
if (device.GetCaps().computeShader) {
    // 使用 Compute 路径
} else {
    // 使用 Fragment 回退路径
}

// 受控特化：仅允许在明确的平台适配层调用
NativeHandle h = device.GetNativeHandle(NativeTypeTag::VulkanDevice);
```

规则：

- 渲染器通用代码禁止调用 `GetNativeHandle`；CI 检查禁止出现在 renderer 通用模块。
- 仅平台适配层、调试工具、性能分析器可用，并通过编译开关或目录隔离。
- 文档示例不再使用 `static_cast<VkDevice*>`；Vulkan 中 `VkDevice` 本身是句柄类型，具体转换由后端适配层负责。
- 资源级原生访问（纹理 interop、外部内存导入）只能通过平台适配层提供的专用函数完成，禁止在通用代码中从 `Handle` 反查原生对象。
- `NativeHandle::handle` 为空表示该 tag 不适用于当前后端；调用者必须判空，禁止假定一定可取。
- 新增 `NativeTypeTag` 需评审并同步更新白名单；不接受 `NativeTypeTag::Unknown + void*` 的泛化逃生口。
- `Device::QueryExtension(name, version, out)` 的 `name` 必须来自平台层白名单，`out` 类型由 `name + version` 约定；禁止任意字符串或 `void*` 泛化逃生口。
- `Device::WrapNativeTexture` 仅平台适配层调用；`NativeTextureImportDesc` 必须显式填写格式、用途、初始状态与所有权；`native.handle` 不得为空，`native.type` 必须为对应的纹理 tag，否则返回 `InvalidArgument`；`transferOwnership=false` 时 RHI 只解除引用，不销毁原生对象。导入对象的格式、尺寸、采样数与用途必须满足 `CreateTexture` 的同类校验，不满足返回 `InvalidArgument`/`Unsupported`。

### 5.12 QueryPool

```cpp
enum class QueryType : uint32_t { Timestamp, Occlusion, PipelineStatistics };

enum class PipelineStatisticFlags : uint32_t {
    None                        = 0,
    InputAssemblyVertices       = 1u << 0,
    InputAssemblyPrimitives     = 1u << 1,
    VertexShaderInvocations     = 1u << 2,
    // bit3 保留给几何着色阶段（本版本不覆盖，见 1.2）
    FragmentShaderInvocations   = 1u << 4,
    ComputeShaderInvocations    = 1u << 5,
    ClipperInvocations          = 1u << 6,
    ClipperPrimitivesOut        = 1u << 7,
};

struct QueryPoolDesc {
    QueryType type = QueryType::Timestamp;
    uint32_t count = 0;                          // 查询槽数量，必须 <= Caps.maxQueriesPerPool
    PipelineStatisticFlags statistics = PipelineStatisticFlags::None; // 仅 PipelineStatistics 使用
    const char* debugName = nullptr;
};

// 管线统计多计数器结果；未在 QueryPoolDesc.statistics 中启用的字段为 0
struct PipelineStatisticsData {
    uint64_t inputAssemblyVertices = 0;
    uint64_t inputAssemblyPrimitives = 0;
    uint64_t vertexShaderInvocations = 0;
    uint64_t fragmentShaderInvocations = 0;
    uint64_t computeShaderInvocations = 0;
    uint64_t clipperInvocations = 0;
    uint64_t clipperPrimitivesOut = 0;
};

struct QueryResult {
    uint64_t value = 0;                   // 时间戳：tick；遮挡：通过样本数；PipelineStatistics 时不使用
    PipelineStatisticsData pipelineStats; // 仅 QueryType::PipelineStatistics 使用
    bool available = false;               // false 表示 GPU 尚未写入或结果不可用
};
```

说明：

- `QueryPool` 是句柄对象，由 `Device::CreateQueryPool` 创建、`Device::Destroy` 销毁；写入通过 `CommandList` 录制，读取通过 `Device::GetQueryResults`。
- `QueryPoolDesc.count == 0` 返回 `InvalidArgument`；超过 `Caps.maxQueriesPerPool` 返回 `Unsupported`。
- `PipelineStatisticFlags` 按 5.1 的位标志规则使用（提供 `operator|`，禁止直接 `==`）。
- 时间戳：`value` 为 GPU tick，换算纳秒为 `value * 1e9 / Caps.timestampFrequencyHz`；`Caps.timestampFrequencyHz == 0` 或 `Caps.timestampQuery == false` 时创建返回 `Unsupported`。
- 遮挡查询：`value` 为通过深度/模板测试的样本数；要求 `Caps.occlusionQuery`，且只能在 RenderPass 内使用。
- 管线统计：`QueryPoolDesc.statistics` 必须至少包含一个 flag；后端不支持组合时 `CreateQueryPool` 返回 `Unsupported`。要求 `Caps.pipelineStatisticsQuery`。结果写入 `QueryResult::pipelineStats` 对应字段（未启用的计数器字段置 0），1 个查询索引仍对应 1 个 `QueryResult`。
- 查询池首次使用前必须 `ResetQueryPool`；未重置即写入属使用错误。
- `GetQueryResults` 的 `[first, first + out.size())` 必须落在 `count` 内；`timeoutNs == 0` 时按 `available` 判断单条结果是否就绪，不得读取未就绪的 `value`/`pipelineStats`；`timeoutNs > 0` 时的等待与超时语义见 5.2，超时返回 `Timeout`。
- `BeginQuery`/`EndQuery` 仅接受 `Occlusion` 或 `PipelineStatistics` 查询池，`WriteTimestamp` 仅接受 `Timestamp` 查询池，类型错配返回 `ValidationFailed`。`BeginQuery` 与 `EndQuery` 不得跨越 `BeginRenderPass`/`EndRenderPass` 边界（必须同在 RenderPass 内或同在 RenderPass 外成对出现，违反返回 `ValidationFailed`）；`PipelineStatistics` 仅允许在 `QueueType::Graphics` 队列上于 RenderPass 内或 RenderPass 外（如包裹 Compute `Dispatch`）成对使用（D3D12 禁止在 `Compute` 队列录制管线统计查询，违反返回 `Unsupported`）。`WriteTimestamp(pool, index, point)` 仅允许在 RenderPass 外调用（RenderPass 内返回 `ValidationFailed`），`point` 由后端映射到最接近的管线阶段；`Caps.timestampAtBlit=false` 时在 Copy 队列写时间戳返回 `Unsupported`。
- 查询结果只在对应 `SubmissionToken` 完成后才有效；池在飞行中调用 `ResetQueryPool` 会被 Debug 层拒绝（`Device::Destroy` 走 4.1 延迟销毁水位协议）。
- 不同队列的时间戳独立，跨队列比较需先做时钟校准；RHI 不提供跨队列时间归一化。
- 查询的开销由后端决定；时间戳应成对写入并避免每绘制一次，推荐按 Pass 粒度使用。

### 5.13 Stats

```cpp
struct MemoryStats {
    uint64_t resourceBytes = 0;       // Buffer/Texture 估算占用
    uint64_t stagingBytes = 0;        // 上传暂存
    uint64_t readbackBytes = 0;       // 回读缓冲
    uint64_t pendingDeleteBytes = 0;  // 已销毁但未回收字节数
    uint64_t pendingDeletes = 0;      // 已销毁但未回收的对象数（瞬时值）
};

struct PipelineStats {
    uint64_t cacheHits = 0;
    uint64_t compiles = 0;            // 同步 + 异步
    uint64_t asyncCompiles = 0;
    uint64_t failedCompiles = 0;
    uint64_t livePipelines = 0;
};

struct FrameStats {
    uint64_t frameIndex = 0;
    uint64_t commandListsAcquired = 0;
    uint64_t barriers = 0;
    uint64_t uploadFlushes = 0;
    uint64_t uploadBytes = 0;
    uint64_t drawCalls = 0;
    uint64_t dispatchCalls = 0;
};

struct StatsSnapshot {
    bool enabled = false;             // 统计被编译期/运行期关闭时其余字段为 0
    MemoryStats memory;               // 瞬时值
    PipelineStats pipelines;          // 自上次 ResetStats 起的累计值
    FrameStats frame;                 // 当前帧累计值，帧边界清零
};
```

- `MemoryStats` 与 `livePipelines` 是瞬时值（gauge），其余计数为累计值（counter）。
- `FrameStats` 在每帧开始时由 RHI 清零；`frameIndex` 单调递增。
- 统计只允许近似值（估算字节数），但必须可复现：同一输入与后端应产生相同计数。
- 统计更新只允许原子自增/轻量采样，禁止在绘制热路径做分配、加锁或字符串格式化。
- 关闭统计时（Release 或运行期开关），`GetStats` 返回 `enabled=false` 与全零；不得因关闭统计改变渲染结果。
- `ResetStats` 清空累计计数器与 `FrameStats` 的计数字段，但保留 `frameIndex` 继续单调递增；不清空 `MemoryStats`。

### 5.14 BindlessHeap

```cpp
enum class BindlessType : uint32_t { SampledTexture, StorageTexture, Sampler, Buffer };

struct BindlessIndex {
    BindlessType type = BindlessType::SampledTexture; // 决定着色器数组
    uint32_t slot = 0;        // 0 表示无效；在所属类型索引空间内从 1 开始
    uint32_t generation = 0;  // 仅 CPU 侧校验，不进入着色器 ABI
    uint32_t heapId = 0;      // 仅 CPU 侧校验所属堆，由 Device 单调分配，不进入着色器 ABI
    bool IsValid() const { return slot != 0 && heapId != 0; }
};

struct BindlessHeapDesc {
    uint32_t sampledTextures = 0;   // 各分项必须 <= 对应 Caps.maxBindless*
    uint32_t storageTextures = 0;
    uint32_t samplers = 0;
    uint32_t buffers = 0;
    const char* debugName = nullptr;
};

class BindlessHeap {
public:
    [[nodiscard]] virtual Result Allocate(BindlessType, BindlessIndex* out) = 0;
    [[nodiscard]] virtual Result WriteTexture(BindlessIndex, Handle<TextureView>) = 0;
    [[nodiscard]] virtual Result WriteStorageTexture(BindlessIndex, Handle<TextureView>) = 0;
    [[nodiscard]] virtual Result WriteSampler(BindlessIndex, Handle<Sampler>) = 0;
    [[nodiscard]] virtual Result WriteBuffer(BindlessIndex, Handle<Buffer>,
                                             uint64_t offset, uint64_t size) = 0;
    // lastUses：该槽位在各使用队列上的最后引用 token；全部完成后槽位才可复用
    [[nodiscard]] virtual Result Free(BindlessIndex, std::span<const SubmissionToken> lastUses) = 0;
};
```

契约：

1. 每个类型独立计数，容量即 `BindlessHeapDesc` 的对应分项；四项容量不得全为 0（全为 0 返回 `InvalidArgument`）；`CreateBindlessHeap` 要求各分项不超过对应 `Caps.maxBindless*`，且四项之和（按 64 位累加防溢出）不超过 `Caps.maxBindlessDescriptors`，超出返回 `Unsupported`，不得静默截断（`Caps.maxBindless*` 与 `Caps.maxBindlessDescriptors` 均已扣除保留的 `slot=0` 占位，后端填充 Caps 时须预留对应保留槽位）。耗尽返回 `OutOfMemory`，不得越界复用。
2. `slot=0` 保留为无效索引；索引校验按固定顺序执行（与 4.16 一致）：先检 `slot == 0`（返回 `InvalidHandle`），再检 `heapId` 与目标堆是否匹配（不匹配返回 `ValidationFailed`，优先于越界判定以准确区分跨堆误用），再检 `slot >= pool.slots.size()`（越界返回 `InvalidHandle`），最后检槽位处于已分配状态且 `generation` 匹配（不匹配返回 `StaleHandle`）。着色器只接收 `slot`，`generation` 与 `heapId` 仅用于 CPU 校验。
3. `Write*` 的调用方法必须与 `BindlessIndex.type` 一致（如 `WriteTexture` 仅接受 `SampledTexture`），否则返回 `InvalidArgument`；各类型维护独立槽位池 `pools_[type]`，索引校验严格遵循契约 2 与 4.16 的顺序（`slot == 0` → `heapId` → 越界 → `state/generation`）。目标资源用途与视图格式必须与槽位类型匹配（`WriteTexture` 需 `TextureUsage::Sampled` 且视图格式支持 `FormatSupport::Sampled`，`WriteStorageTexture` 需 `TextureUsage::Storage`、视图类型不得为 `Cube`/`CubeArray`、视图格式支持 `FormatSupport::Storage` 且视图解析后 `mipCount == 1`、源纹理 `sampleCount == 1`，`WriteBuffer` 需 `BufferUsage::Storage` 且禁止传入 `MemoryType::Upload` 缓冲（Upload 缓冲仅允许以只读 `ReadOnlyStorageBuffer` 经 `BindingSet` 绑定，见 5.10），对应 ABI 中的存储缓冲数组），不匹配返回 `ValidationFailed`。
4. `Free` 必须携带该槽位**所有使用队列**的最后提交 token；`lastUses` 中若包含无效、未签发、跨 Device 的 token 或 SwapChain `imageReady` 凭据（非队列提交 token）均返回 `InvalidArgument`；任一 token 未完成前槽位不得复用。`generation` 在 `Free` 时立即递增（旧索引即时失效），槽位复用时沿用该代际。跨队列只比较 token 完成性，不比较数值；槽位从未被提交引用时允许传空 span。
5. 只要存在尚未完成的在飞提交引用该堆：`Caps.bindlessUpdateAfterBind=false` 下再 `Write*` 返回 `InvalidState`（N 帧并行下调用者应按帧槽维护多份堆，或由后端内部多缓冲描述符副本）；为 `true` 时允许，但更新只保证对**更新完成后录制**的提交可见。不得更新仍可能被在飞提交读取的槽位（调用者负责同步），否则 Debug 层报 `ValidationFailed`，Release 下未定义。
6. 未写入槽位被着色器访问：`Caps.bindlessPartiallyBound=true` 时定义为"空资源"（采样返回 0、缓冲读取返回 0），否则属使用错误，Debug 层报 `ValidationFailed`。
7. 堆不拥有槽位引用的 `TextureView`/`Sampler`/`Buffer`；被引用对象销毁后槽位内容未定义，Debug 层告警，调用者应先 `Free` 或重写。
8. `Destroy(Handle<BindlessHeap>)` 延迟销毁：所有引用该堆的提交完成后才释放；销毁后全部 `BindlessIndex` 失效。
9. 索引只在所属堆与所属类型内有效；跨堆或跨类型混用属使用错误（Debug 层报 `ValidationFailed`）。
10. **着色器 ABI（v1.0 冻结）**：`BindingType::BindlessTable` 在管线布局中展开为 4 个连续绑定，顺序固定为 `[SampledTexture[], StorageTexture[], Sampler[], Buffer[]]`；每个数组有独立索引空间，`slot` 即数组下标（0 为 null，因此底层数组长度为该类型容量 + 1；后端填充 `Caps.maxBindless*` 时已为各保留 `slot=0` 预留空间，保证合法堆创建不越过硬件描述符上限）。ABI 变更需提升 RHI 主版本并在附录 C 记录，禁止后端私自调整顺序或索引空间。
11. `WriteBuffer` 的 `size == 0` 表示从 `offset` 到 Buffer 末尾；解析后的 `size` 须满足 `size > 0`（即 `offset < buffer.size`）且为 4 字节倍数（满足 D3D12 Raw Buffer 视图对齐）、`offset` 必须是 `Caps.minStorageBufferOffsetAlignment` 的倍数且 `offset + size <= buffer.size`（不满足返回 `InvalidArgument`）；解析后的可见范围不得超过 `Caps.maxStorageBufferRange`（`kUnlimited` 表示不限制，超出返回 `Unsupported`）。
12. **自动屏障边界**：通过 `BindlessHeap` 间接索引访问的资源不参与 4.2 自动屏障推断（提交期无法静态得知着色器动态访问的槽位集合）。即便处于自动屏障模式，调用者在提交引用该资源的 Bindless 绘制/分发前，也必须通过显式 `ResourceBarrier` 将其转换至 `ShaderRead`/`StorageRead`/`StorageWrite`/`StorageReadWrite`（自动模式按 5.3 保留显式屏障并同步更新全局状态表）；同理，经 Bindless 间接写入的资源若发生同状态写后写（如连续两次分发写同一存储资源），自动模式同样无法推断，调用者也必须显式插入写后写屏障。

### 5.15 TransientResourcePool

```cpp
struct TransientTextureDesc {
    TextureDesc desc;
    uint32_t firstUse = 0;   // 帧内 pass 序号（含）
    uint32_t lastUse = 0;    // 帧内 pass 序号（含），必须 >= firstUse
};

struct TransientBufferDesc {
    BufferDesc desc;
    uint32_t firstUse = 0;
    uint32_t lastUse = 0;
};

struct TransientPoolDesc {
    uint64_t budgetBytes = 0;      // 0 表示后端默认策略（仍受 Device 预算约束）；>0 时为硬上限
    uint32_t maxLiveTextures = kUnlimited;  // kUnlimited 表示不限制
    uint32_t maxLiveBuffers = kUnlimited;
    const char* debugName = nullptr;
};

class TransientResourcePool {
public:
    virtual void BeginFrame(uint64_t frameIndex) = 0;
    // 声明本帧 pass 总数，Acquire 的 [firstUse, lastUse] 必须落在 [1, passCount] 内
    [[nodiscard]] virtual Result DeclarePasses(uint32_t passCount) = 0;
    // 显式推进帧内 pass 序号；用于括号校验与调试，不再限制 Acquire 的未来区间
    virtual uint32_t BeginPass() = 0;    // 返回单调递增的 pass 序号（帧内从 1 开始）
    virtual void EndPass() = 0;
    [[nodiscard]] virtual Result AcquireTexture(const TransientTextureDesc&, Handle<Texture>& out) = 0;
    [[nodiscard]] virtual Result AcquireBuffer(const TransientBufferDesc&, Handle<Buffer>& out) = 0;
    [[nodiscard]] virtual Result EndFrame() = 0;   // 归还逻辑资源；物理内存在帧完成后复用
    virtual uint64_t GetPeakBytes() const = 0;     // 遥测用；含对齐碎片，不保证精确
    virtual uint64_t GetBudgetBytes() const = 0;
};
```

契约：

1. `BeginFrame`/`EndFrame` 必须配对；`DeclarePasses(passCount)` 的 `passCount` 必须 `>= 1`，且必须在 `BeginFrame` 之后、任何 `Acquire*` 之前调用且只能调用一次；`Acquire*` 只允许在两者之间，否则返回 `InvalidState`（`passCount == 0` 返回 `InvalidArgument`）。
2. `firstUse/lastUse` 由渲染器按实际提交顺序给出，且必须落在 `DeclarePasses` 声明的 `[1, passCount]` 内；`BeginPass/EndPass` 只用于括号校验与调试，不限制 Acquire 的 `lastUse` 必须早于当前 pass。区间重叠的资源不得共享内存。池不得自行重排或推导依赖。区间越界或未声明返回 `InvalidArgument`。
3. 仅允许 `MemoryType::GpuOnly` 与 `SharingMode::Exclusive`；`TransientBufferDesc.desc` 或 `TransientTextureDesc.desc` 的 `memory` 非 `GpuOnly` 或 `sharing` 非 `Exclusive` 时返回 `InvalidArgument`。`usage` 允许包含 `CopyDst`，但纹理禁止声明 `TextureUsage::Present`（违反返回 `InvalidArgument`）。
4. 池强制 `initialState = Undefined`，内容不保留；`TransientTextureDesc.desc.initialState` 或 `TransientBufferDesc.desc.initialState` 非 `Undefined` 返回 `InvalidArgument`；对别名资源首次使用 `LoadOp::Load` 返回 `ValidationFailed`。
5. 返回句柄由池拥有：`Device::Destroy` 返回 `ValidationFailed`；`EndFrame` 通过 Device 内部槽位接口批量递增代际并立即失效（非公共 API），此后使用返回 `StaleHandle`。基于瞬态资源创建的 `TextureView`/`BufferView` 在 `EndFrame` 时随源句柄一并自动失效并按帧水位回收（调用者无需手动销毁；在 `EndFrame` 前显式 `Destroy` 亦合法，`EndFrame` 后再 `Destroy` 返回 `StaleHandle`）。
6. `budgetBytes > 0`、`maxLiveTextures` 与 `maxLiveBuffers`（非 `kUnlimited` 时）均为硬上限，单帧活跃数或字节数超出均返回 `OutOfMemory`；`maxLiveTextures == 0` 或 `maxLiveBuffers == 0` 合法，表示禁止该池分配对应类型资源（调用对应 `Acquire*` 返回 `OutOfMemory`）；禁止静默溢出到 Device 直接分配。
7. `EndFrame` 只做逻辑归还，并按 4.1 策略内部捕获当前各队列 `lastSubmittedValue` 作为本帧物理块的回收水位（因此必须在所有使用本帧瞬态资源的 `Queue::Submit` 之后调用）；各队列均追上该水位后才可物理复用。
8. 手动屏障模式下，池仅在发生物理内存复用时插入底层所需的**纯别名内存屏障**（如 D3D12 `D3D12_RESOURCE_BARRIER_TYPE_ALIASING` / Vulkan 内存依赖，不执行资源状态/布局转换），且该屏障必须插入在复用资源于 IR 中的**首次显式 `ResourceBarrier` 或首次使用事件（取较早者）之前**；包括首次 `Undefined → target` 在内的全部状态转换仍完全由调用者通过显式 `ResourceBarrier` 负责。
9. 池不负责帧图调度、区间划分与跨队列负载均衡（见 1.2）。

### 5.16 AccelerationStructure

```cpp
enum class AccelerationStructureType : uint32_t { BottomLevel, TopLevel };
enum class AccelerationStructureBuildMode : uint32_t { Build, Update };
enum class AccelerationStructureCopyMode : uint32_t { Clone, Compact };

struct TriangleGeometryDesc {
    Handle<Buffer> vertexBuffer;      // 必须声明 BufferUsage::AccelerationStructureInput
    uint64_t vertexOffset = 0;        // 字节
    uint32_t vertexCount = 0;
    uint32_t vertexStride = 12;       // 当前版本仅支持 12（3×float32）或 16（4×float32）
    Handle<Buffer> indexBuffer;       // Build 期为空表示按顶点顺序构建；创建/查询尺寸期允许为空，以 indexCount > 0 判定是否为索引几何
    uint64_t indexOffset = 0;
    uint32_t indexCount = 0;
    IndexFormat indexFormat = IndexFormat::UInt32;
    bool opaque = true;               // 几何确为不透明时置 true，后端可跳过 any-hit；若需 any-hit 做 alpha test 必须置 false
};

struct AabbGeometryDesc {
    Handle<Buffer> buffer;            // 必须声明 BufferUsage::AccelerationStructureInput
    uint64_t offset = 0;
    uint32_t count = 0;
    uint32_t stride = 24;             // 6×float32：min xyz + max xyz
};

struct GeometryDesc {
    enum class Kind : uint32_t { Triangles, Aabbs } kind = Kind::Triangles;
    TriangleGeometryDesc triangles;   // Kind::Triangles
    AabbGeometryDesc aabbs;           // Kind::Aabbs
};

struct AccelerationStructureDesc {
    AccelerationStructureType type = AccelerationStructureType::BottomLevel;
    std::span<const GeometryDesc> geometries; // BottomLevel 必填（explicitSize>0 时忽略）；TopLevel 忽略
    uint32_t maxInstanceCount = 0;            // TopLevel 必填（explicitSize>0 时忽略）
    uint64_t explicitSize = 0;                // 0 表示按描述推导；仅 Compact 目标填压缩后大小
    Handle<AccelerationStructure> compactSource; // explicitSize>0 时必填，且必须同类型
    bool allowUpdate = false;                 // 创建时冻结；需 Caps.rayTracingUpdate
    bool allowCompaction = false;             // 创建时冻结；需 Caps.rayTracingCompaction
    const char* debugName = nullptr;
};

// 构建提示：只影响性能与内存，不改变结果语义；后端不支持时忽略
enum class AccelerationStructureBuildFlags : uint32_t {
    None = 0, PreferFastTrace = 1u << 0, PreferFastBuild = 1u << 1, MinimizeMemory = 1u << 2,
};

struct AccelerationStructureBuildDesc {
    Handle<AccelerationStructure> dst;
    AccelerationStructureBuildMode mode = AccelerationStructureBuildMode::Build;
    AccelerationStructureBuildFlags flags = AccelerationStructureBuildFlags::None;
    std::span<const GeometryDesc> geometries; // BottomLevel Build 必填（Update 为空表示沿用上次 Build/Update 的几何，Clone 目标首次 Update 不得为空）；TopLevel 忽略
    // TopLevel 实例数据（Build 与 Update 均可提供；Update 时仅当 instanceBuffer 无效且 instanceCount == 0 表示沿用上次实例，仅一项为空或 Clone 目标首次 Update 传空返回 InvalidArgument）
    Handle<Buffer> instanceBuffer;            // 必须声明 BufferUsage::AccelerationStructureInput
    uint64_t instanceOffset = 0;
    uint32_t instanceCount = 0;
};

struct AccelerationStructureBuildSizes {
    uint64_t resultBytes = 0;         // 结果 AS 大小（Compact 前的上限）
    uint64_t buildScratchBytes = 0;   // Build 所需 scratch
    uint64_t updateScratchBytes = 0;  // Update 所需 scratch；不支持 Update 时为 0
};

class AccelerationStructure {
public:
    virtual AccelerationStructureType GetType() const = 0;
    virtual uint64_t GetDeviceAddress() const = 0; // 供 TLAS 实例/着色器使用；0 表示不可用
    virtual uint64_t GetSize() const = 0;          // 当前实际占用（含压缩后大小）
    virtual bool IsBuilt() const = 0;              // 是否至少完成过一次初始化构建（Build/Clone/Compact）且首次构建已在 GPU 侧完成（单调置 true，不因后续在飞 Update 退回 false）；查询压缩尺寸须以 4.18 的 IsBuildCompleteOnCpu 为准
};
```

```cpp
// TLAS 实例标志位（与 Vulkan VkGeometryInstanceFlagBitsKHR / D3D12 D3D12_RAYTRACING_INSTANCE_FLAGS 二进制一致）
enum class AccelerationStructureInstanceFlags : uint8_t {
    None                          = 0,
    TriangleCullDisable           = 1u << 0,
    TriangleFrontCounterClockwise = 1u << 1,
    ForceOpaque                   = 1u << 2,
    ForceNoOpaque                 = 1u << 3,
};
```

**TLAS 实例结构（RHI 定义，渲染器按此填充 `instanceBuffer`，共 64 字节）：**

| 偏移 | 字段 | 类型 | 说明 |
| --- | --- | --- | --- |
| 0 | transform | 12 × float | 行主序 3×4 变换 |
| 48 | instanceCustomIndex:24 / mask:8 | uint32 | 低 24 位自定义索引，高 8 位可见性掩码 |
| 52 | sbtRecordOffset:24 / flags:8 | uint32 | 命中组偏移与 `AccelerationStructureInstanceFlags` 位掩码 |
| 56 | accelerationStructure | uint64 | 引用的 BLAS `GetDeviceAddress()` |

记录步长固定 64 字节、按 16 字节对齐；内存布局及 `AccelerationStructureInstanceFlags` 位定义与 Vulkan `VkAccelerationStructureInstanceKHR` 和 D3D12 `D3D12_RAYTRACING_INSTANCE_DESC` 二进制兼容，无需后端转换（支持 `GpuOnly` 实例缓冲）。

契约：

1. 创建：`Caps.rayTracing=false` 返回 `Unsupported`；非 Compact 目标（`explicitSize == 0`）时，`TopLevel` 的 `maxInstanceCount` 必须 > 0，`BottomLevel` 的 `geometries` 不得为空；Compact 目标（`explicitSize > 0`）时 `geometries` 与 `maxInstanceCount` 均被忽略（由 `compactSource` 继承），`compactSource` 必须有效、以 `allowCompaction=true` 创建并已在 CPU 侧完成构建（未构建完成返回 `NotReady`，`allowCompaction=false` 返回 `Unsupported`），`type` 必须与源 AS 相同、`explicitSize >= GetAccelerationStructureCompactedSize(compactSource)`，且 `allowUpdate`/`allowCompaction` 必须为 `false`，否则 `InvalidArgument`。创建与构建描述中的 span 只在调用期间有效，RHI 必须拷贝几何/实例配置（见 3.4）。
2. `allowUpdate`/`allowCompaction` 创建时冻结。`Update` 要求 `allowUpdate=true` 且 `Caps.rayTracingUpdate=true`，否则 `Unsupported`。
3. `Build`/`Update` 只能通过 `CommandList::BuildAccelerationStructure` 录制；`BottomLevel` 的 `Build` 传入的 `geometries` 必须与创建时 `AccelerationStructureDesc::geometries` 的几何数量与类型一致，且各几何的 `vertexCount`/`indexCount`/`count` 不得超过创建时声明的上限（否则返回 `InvalidArgument`）；`Update` 只能作用于曾 `Build` 或 `Clone` 过的同一 `dst`，几何类型、几何数量、各几何的图元数（`vertexCount`/`indexCount`/AABB `count`）及 TLAS 的 `instanceCount` 均不得相对上一次 `Build`（或 `Clone` 继承结构）改变（隐藏实例须将 mask 或 BLAS 地址置 0，违反返回 `InvalidArgument`）；`Clone` 仅继承结构元数据而不继承源输入缓冲句柄，对 `Clone` 目标的首次 `Update` 必须显式提供有效 `geometries` 或 `instanceBuffer`/`instanceCount`（传空返回 `InvalidArgument`）。`TopLevel` 的 `Build` 必须提供 `instanceBuffer` 且 `instanceCount > 0`；TLAS 实例数不得超过 `maxInstanceCount`。
4. 结果 AS 在被 `DispatchRays`、TLAS 构建或 `CopyAccelerationStructure` 引用前必须已有前置构建：同队列内通过命令顺序与自动/手动屏障保证，跨队列必须通过 `waitTokens` 等待构建提交 token；缺少前置构建或跨队列依赖时 Debug 层报 `ValidationFailed`，Release 下未定义。仅当需要 CPU 侧查询压缩尺寸（`GetAccelerationStructureCompactedSize`）或销毁源 AS 时，才需等待构建 token 在 CPU 侧完成。
5. `CopyAccelerationStructure(Clone)` 要求源已构建、`dst.type == src.type`、`dst.GetSize() >= src.GetSize()`（`TopLevel` 还须满足 `dst.maxInstanceCount >= src` 当前实例数），且 `dst` 不得开启 `src` 未开启的 `allowUpdate`/`allowCompaction`（即 `(!dst.allowUpdate || src.allowUpdate) && (!dst.allowCompaction || src.allowCompaction)`，不满足返回 `InvalidArgument`）；`Clone` 提交时 `dst` 同步继承 `src` 当前的运行时几何结构、各几何图元数及 TLAS `instanceCount`，后续对 `dst` 执行 `Update` 须相对该继承结构保持不变；`Compact` 要求 `dst` 为 Compact 目标（`explicitSize > 0`、`allowCompaction=false` 且创建时声明的 `compactSource == src`）、`Caps.rayTracingCompaction=true`，且源构建完成（不满足返回 `InvalidArgument`/`Unsupported`）。`Clone`/`Compact` 在 GPU 侧完成后目标 AS 均视为已构建（提交时即更新 `initialBuildQueue`/`initialBuildValue`（若首次构建）与 `lastWriteQueue`/`lastWriteValue`，GPU 完成后 `IsBuilt() == true`）。完整时序：创建源 AS（`allowCompaction=true`）→ `Build` → 等待对应 `SubmissionToken` 完成 → `GetAccelerationStructureCompactedSize(src, &n)` → 以 `explicitSize=n` 创建目标 AS → `CopyAccelerationStructure(Compact)` → 等待 token 完成。压缩后 `dst.GetSize()` 反映实际大小，源 AS 在压缩完成后才可复用/销毁。
6. scratch 由 RHI 内部池分配并在对应提交完成后回收；调用者不管理 scratch，也不得假设其生命周期。`GetAccelerationStructureBuildSizes` 仅用于容量规划与观测；压缩后的实际大小以 `GetAccelerationStructureCompactedSize` 为准。
7. `CreateAccelerationStructure` 与 `GetAccelerationStructureBuildSizes` 仅使用 `geometries` 中的几何类型、最大图元数、索引模式（`indexCount > 0` 与 `indexFormat`）与步长，允许其中缓冲句柄为 `{}`：对于 `TriangleGeometryDesc`，创建与查询尺寸期统一以 `indexCount > 0` 判定为索引几何（须满足 `vertexCount > 0` 且 `indexCount` 为 3 的倍数，按 `indexCount / 3` 计算最大图元数），`indexCount == 0` 判定为非索引几何（须满足 `vertexCount > 0` 且为 3 的倍数，按 `vertexCount / 3` 计算最大图元数），`Build` 期不得改变该几何体“有索引/无索引”的模式或 `indexFormat`（否则返回 `InvalidArgument`）。在 `BuildAccelerationStructure` 构建期，几何/实例输入缓冲必须有效、声明 `BufferUsage::AccelerationStructureInput` 且偏移/范围不越界，否则 `InvalidArgument`：`TriangleGeometryDesc` 的 `vertexOffset` 须 4 字节对齐、`vertexStride` 须为 12 或 16 且 `vertexCount > 0`，索引几何必须提供有效 `indexBuffer` 且 `indexOffset` 按 `IndexFormat`（2/4 字节）对齐、`indexCount > 0` 为 3 的倍数（非索引几何须 `indexBuffer` 为空、`indexCount == 0` 且 `vertexCount` 为 3 的倍数）；`AabbGeometryDesc` 要求 `count > 0`、`offset` 与 `stride` 须满足 8 字节对齐且 `stride >= 24`；`AccelerationStructureBuildDesc` 的 `instanceOffset` 须满足 16 字节对齐。输入缓冲在构建完成前不得被改写。
8. `AccelerationStructure` 参与延迟销毁：销毁时记录各队列水位，飞行中的构建/引用完成前不释放。
9. TLAS 只能通过 `BindingType::AccelerationStructure` 绑定；BLAS 不可直接绑定，只能被 TLAS 实例引用。
10. `GetAccelerationStructureBuildSizes` 依据 `AccelerationStructureDesc`（含 `type`/`geometries`/`maxInstanceCount`/`allowUpdate`/`allowCompaction`）与 `flags` 计算尺寸上限（忽略 `explicitSize`/`compactSource`）；`allowUpdate=false` 时 `updateScratchBytes` 返回 0。Compact 目标的实际大小只以 `GetAccelerationStructureCompactedSize` 为准。

### 5.17 ShaderBindingTable

```cpp
enum class SbtRegion : uint32_t { RayGen, Miss, Hit, Callable };

struct ShaderBindingTableDesc {
    Handle<RayTracingPipeline> pipeline; // 必填：记录编码依赖管线
    uint32_t rayGenRecords = 1;          // 必须 >= 1
    uint32_t missRecords = 0;
    uint32_t hitRecords = 0;
    uint32_t callableRecords = 0;
    uint32_t maxLocalDataSize = 0;       // 每条记录附加局部数据上限（字节）
    bool allowLocalDataUpdate = false;   // Build 后允许只更新局部数据区（避免整表重建）
    const char* debugName = nullptr;
};

struct SbtRecord {
    SbtRegion region = SbtRegion::RayGen;
    uint32_t index = 0;                     // 区域内记录索引
    uint32_t groupIndex = 0;                // RayTracingPipelineDesc.groups 的下标
    std::span<const std::byte> localData;   // 长度 <= maxLocalDataSize；RHI 拷贝
};

class ShaderBindingTable {
public:
    [[nodiscard]] virtual Result WriteRecord(const SbtRecord&) = 0;
    [[nodiscard]] virtual Result Build() = 0;   // 校验完整性并生成后端记录
    // Build 后只更新局部数据；要求 allowLocalDataUpdate=true 且该记录未被在飞提交引用
    [[nodiscard]] virtual Result UpdateLocalData(SbtRegion, uint32_t index,
                                                 std::span<const std::byte> localData,
                                                 const SubmissionToken& readyAfter) = 0;
    virtual bool IsBuilt() const = 0;
    virtual uint32_t GetRecordCount(SbtRegion) const = 0;
    virtual uint32_t GetRecordStride(SbtRegion) const = 0; // 含对齐后的实际步长（字节）
    virtual Handle<Buffer> GetBuffer() const = 0;          // 调试/回读用；不得改写
};
```

布局规则（RHI 计算，渲染器不得假设固定值）：

1. 四个区域顺序固定为 RayGen → Miss → Hit → Callable，区域起始偏移按后端要求对齐（统一不小于 64 字节），区域之间允许填充但不得重叠。
2. 记录步长 = 对齐(后端着色器标识大小 + `maxLocalDataSize`)；v1.0 四个区域使用同一 `handleSize` 与同一 `maxLocalDataSize`，因此步长相同；后端若要求按区域使用不同的标识大小时，步长可按区域计算，但仍须按 64 字节对齐。
3. `GetRecordStride` 返回实际步长，供渲染器计算局部数据偏移与容量；写记录仍统一走 `WriteRecord`/`UpdateLocalData`，不得直接按步长写缓冲。
4. 记录缓冲由 SBT 内部持有并包含 `BufferUsage::CopySrc`（支持经 `CopyBuffer` 只读回读），`GetBuffer` 只用于调试/回读，调用者不得写入且不得对其调用 `Device::Destroy`（返回 `ValidationFailed`）；局部数据变更只能经 `UpdateLocalData`。

契约：

1. `Caps.rayTracing=false` 返回 `Unsupported`；`pipeline` 必须有效且状态为 `Ready`。
2. 同一 `groupIndex` 可被多条记录复用（用于不同局部数据），但必须指向同类型的组，否则 `InvalidArgument`；单个 SBT 的总记录数超过 `Caps.maxSbtRecords`（`kUnlimited` 表示无独立限制）返回 `Unsupported`；记录缓冲分配失败返回 `OutOfMemory`。`localData.size() > maxLocalDataSize` 返回 `InvalidArgument`。
3. `WriteRecord` 与 `Build` 必须串行；`Build` 后不可再写完整记录（避免描述符撕裂）。若 `allowLocalDataUpdate=true`，可经 `UpdateLocalData` 只更新局部数据区，不必重建整表。
4. `Build` 时 RayGen 区域每条记录都必须已写；Miss/Hit/Callable 允许留空，但 dispatch 偏移不得指向空记录（Debug 层校验）。
5. 一个 SBT 只能绑定到创建它时的同一 `RayTracingPipeline`；跨管线使用返回 `ValidationFailed`。在 SBT 仍存活时销毁其所属 `RayTracingPipeline` 属使用错误，Debug 层报 `ValidationFailed`。
6. SBT 参与延迟销毁：销毁时按引用它的提交 token 水位回收。
7. `UpdateLocalData` 要求 `allowLocalDataUpdate=true` 且已 `Build`（否则返回 `InvalidState`）、目标区域 `index` 不越界、该记录已写且 `localData.size() <= maxLocalDataSize`（否则返回 `InvalidArgument`）；`readyAfter` 必须是引用该 SBT 的最后一次 `Queue::Submit` 队列提交 token（若 SBT `Build` 后从未被任何提交引用，允许传入无效 token `{}`；传入未签发、跨 Device 或 SwapChain `imageReady` 凭据返回 `InvalidArgument`），未完成前更新返回 `InvalidState`。更新只保证对更新完成后录制的提交可见。

### 5.18 RayTracingPipeline 与网格着色管线

```cpp
struct ShaderGroupDesc {
    ShaderStage type = ShaderStage::RayGen; // 仅允许 RayGen/Miss/ClosestHit/Intersection/Callable；Hit 组类型取 ClosestHit 或 Intersection
    // RayGen/Miss/Callable 组必填 shader；Hit 组 shader 必须为空
    Handle<Shader> shader;
    // Hit 组（type 为 ClosestHit 或 Intersection）：closestHit 与 intersection 至少一个有效
    Handle<Shader> closestHit;
    Handle<Shader> anyHit;                  // 可选
    Handle<Shader> intersection;            // 可选；程序化几何
};

struct RayTracingPipelineDesc {
    Handle<PipelineLayout> layout;           // 与 PipelineDesc 统一使用布局句柄
    std::span<const ShaderGroupDesc> groups; // 至少一个 RayGen 组
    uint32_t maxRecursionDepth = 1;          // 满足 1 <= depth <= Caps.maxRayRecursionDepth
    uint32_t maxPayloadSize = 0;             // 字节；0 表示由着色器反射推导
    uint32_t maxAttributeSize = 8;           // 字节；默认 2×float
    const char* debugName = nullptr;
};

class RayTracingPipeline {
public:
    virtual PipelineStatus GetStatus() const = 0; // Ready 才能绑定
    virtual uint32_t GetGroupCount() const = 0;
    [[nodiscard]] virtual Result GetGroupType(uint32_t groupIndex, ShaderStage* out) const = 0;
};

struct DispatchRaysDesc {
    Handle<ShaderBindingTable> sbt;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 1;
    uint32_t rayGenIndex = 0;    // SBT RayGen 区域记录索引
    uint32_t missIndex = 0;      // SBT Miss 区域起始记录
    uint32_t hitGroupIndex = 0;  // SBT Hit 区域起始记录
    uint32_t callableIndex = 0;  // SBT Callable 区域起始记录
};

struct DispatchRaysIndirectDesc {
    Handle<ShaderBindingTable> sbt;
    Handle<Buffer> args;         // 3×uint32：width/height/depth；必须声明 BufferUsage::Indirect | BufferUsage::Storage
    uint64_t argsOffset = 0;     // 必须满足 4 字节对齐
    uint32_t rayGenIndex = 0;
    uint32_t missIndex = 0;
    uint32_t hitGroupIndex = 0;
    uint32_t callableIndex = 0;
};
```

契约：

1. `CreateRayTracingPipeline` 要求 `Caps.rayTracing=true`；`groups` 至少含一个 `RayGen` 组，否则 `InvalidArgument`。
2. `RayGen`/`Miss`/`Callable` 组必须填对应阶段的 `shader`（`ShaderStage::RayGen`/`Miss`/`Callable`），且 `closestHit`/`anyHit`/`intersection` 必须为空；Hit 组必须使 `closestHit` 与 `intersection` 至少一个有效，`anyHit` 可选，`shader` 必须为空，且填入的 `closestHit`/`anyHit`/`intersection` 必须分别具有 `ShaderStage::ClosestHit`/`AnyHit`/`Intersection` 阶段。Hit 组的 `type` 只能为 `ClosestHit` 或 `Intersection`：提供 `intersection` 时取 `Intersection`（程序化几何 Hit 组，可同时提供 `closestHit`/`anyHit`）；未提供 `intersection` 而提供 `closestHit` 时取 `ClosestHit`（三角形 Hit 组）；`anyHit` 只作附加着色器，不能单独决定组类型，`type == AnyHit` 的组返回 `InvalidArgument`。违反返回 `InvalidArgument`。
3. `maxRecursionDepth == 0` 返回 `InvalidArgument`，大于 `Caps.maxRayRecursionDepth` 返回 `Unsupported`。`maxPayloadSize`/`maxAttributeSize` 超过 `Caps.maxRayPayloadSize`/`Caps.maxRayAttributeSize`（非 `kUnlimited` 时）返回 `Unsupported`。
4. `DispatchRays` 的 `width*height*depth` 不得超过 `Caps.maxRayDispatchInvocations`（`kUnlimited` 表示 RHI 不额外限制总调用数，仍受后端单维最大尺寸约束）；任一维为 0 返回 `InvalidArgument`。
5. dispatch 的四个区域索引必须合法：`rayGenIndex < rayGenRecords`；对于 `Miss`/`Hit`/`Callable` 区域，记录数为 0 时对应起始索引必须为 0（传非 0 返回 `InvalidArgument`），记录数 `> 0` 时须满足 `index < recordCount`；越界返回 `InvalidArgument`。
6. 当前版本的光追管线只提供同步创建（`CreateRayTracingPipeline`）：成功返回 `Ok` 且状态为 `Ready`；编译失败返回 `ShaderCompileFailed` 且 `out` 保持无效，不得返回 `Failed` 状态的半初始化句柄。异步光追编译延后，`Create*Async` 不适用于光追管线。
7. 网格着色复用 `Pipeline`：`PipelineType::Mesh` 必须提供 `meshShader`，`taskShader` 可选。`VertexInputLayout` 与顶点缓冲绑定对 Mesh 管线无效，`SetVertexBuffer` 不报错但被忽略。
8. `DispatchMesh` 的单组 workgroup 逐分量受 `Caps.maxMeshWorkgroupSize[0..2]` 约束，组数不受该字段约束；着色器声明的输出顶点/图元数超过 `maxMeshOutputVertices`/`maxMeshOutputPrimitives` 时，可创建期校验拒绝的统一返回 `Unsupported`（对齐 Q-59），否则运行时由 Debug 层告警。
9. `DispatchRaysIndirect` 要求 `Caps.rayTracingIndirect=true`；`args` 须声明 `BufferUsage::Indirect | BufferUsage::Storage`（兼容 D3D12 着色器拼装 `D3D12_DISPATCH_RAYS_DESC`），布局为 3×uint32（width/height/depth），其 SBT 与区域索引校验与直接 dispatch 相同。`DispatchMeshIndirect` 要求 `Caps.meshShaderIndirect=true`，否则 `Unsupported`；v1.0 仅支持单条 3×uint32 组数参数。

### 5.19 命令上下文与池化工具（CommandContext / DescriptorCache / ResourcePool）

本节三类对象位于 `engine/rhi/core/`（[command_context.h](../engine/rhi/core/command_context.h)、[descriptor_cache.h](../engine/rhi/core/descriptor_cache.h)、[resource_pool.h](../engine/rhi/core/resource_pool.h)），是构建在 `Device` / `CommandList` 公共接口之上的**后端无关工具层**：只调用本章已定义的 RHI 接口，不新增后端虚函数，不感知场景、材质或帧图。上层（如 `engine/renderer/graph::RenderGraph`）按需组合使用；不使用时 RHI 核心契约不受影响。

**命令上下文（每线程 / 每帧槽独占）：**

```cpp
struct CommandPoolDesc {
    QueueType queueType = QueueType::Graphics;
    CommandListLevel level = CommandListLevel::Primary;
    AutomaticBarrierMode automaticBarriers = AutomaticBarrierMode::Inherit;
    uint32_t initialCapacity = 4;
    const char* debugName = nullptr;
};

struct CommandContextStats {
    uint64_t poolHits = 0;
    uint64_t poolMisses = 0;
    uint64_t commandListPoolMisses = 0;
    uint64_t allocatedPrimary = 0;
    uint64_t allocatedSecondary = 0;
    uint64_t inFlightCount = 0;
};

class CommandContext {
public:
    virtual ~CommandContext() = default;
    // 帧开始：批量 Reset 已完成 SubmissionToken 的命令列表，准备本帧可用槽位
    [[nodiscard]] virtual Result BeginFrame(uint64_t frameIndex) = 0;
    // 从持久化池分配或复用一个处于 ReadyForBegin 状态的 Primary CommandList
    [[nodiscard]] virtual Result AcquireCommandList(const CommandListDesc& desc,
                                                    Handle<CommandList>& out) = 0;
    // 分配用于 RenderPass 内多线程并行录制的 Secondary CommandList
    [[nodiscard]] virtual Result AcquireSecondaryCommandList(
        const RenderPassInheritanceDesc& inheritance, Handle<CommandList>& out) = 0;
    // 归还录制并提交完成的命令列表，绑定其完成水位
    [[nodiscard]] virtual Result FinalizeAndTrack(Handle<CommandList> cmd,
                                                  const SubmissionToken& token) = 0;
    virtual CommandContextStats GetStats() const = 0;
    virtual void Shutdown() = 0;
};

[[nodiscard]] Result CreateCommandContext(Device& device, const CommandPoolDesc& desc,
                                          std::unique_ptr<CommandContext>& out);
```

契约：

1. `CommandContext` 由调用方按线程或任务槽位独占使用，内部不加跨线程锁（4.10）。
2. 归还的命令列表不立即销毁原生命令缓冲，而是等 `FinalizeAndTrack` 绑定的 `token` 完成后，在后续 `BeginFrame` 批量 `Reset` 复用；处于 `Submitted` 未完成状态的命令列表禁止 `Reset` 或再次出池（与 5.3 状态表一致）。
3. 池中全部命令列表均在飞时允许按受控步长扩容，并累加 `commandListPoolMisses` 供性能观测；稳态帧应达到 100% 池复用。

**描述符缓存（按内容哈希复用 BindingSet）：**

```cpp
struct DescriptorCacheStats { uint64_t cacheHits, cacheMisses, activePools, allocatedSets; };

// 按着色器阶段与更新频率拆分的绑定布局约定
struct StageSplitBindingHint {
    ShaderStageFlags stageMask = ShaderStageFlags::AllGraphics;
    uint32_t setSlot = 0;          // 0: 帧全局, 1: Pass级, 2: Vertex阶段, 3: Fragment阶段
    bool allowCachedReuse = true;  // 命中相同资源版本摘要时跳过后端描述符重写
};

struct DescriptorCacheDesc {
    uint32_t maxIdleFrames = 64;
    uint32_t setsPerPoolHint = 128;
};

uint64_t ComputeBindingSetHash(const BindingSetDesc& desc);

class DescriptorCache {
public:
    virtual ~DescriptorCache() = default;
    virtual void BeginFrame(uint64_t frameIndex) = 0;
    [[nodiscard]] virtual Result AcquireOrUpdateSet(const BindingSetDesc& desc, uint64_t contentHash,
                                                    Handle<BindingSet>& out) = 0;
    // allowCachedReuse == false 时直接创建受帧生命周期托管的临时集
    [[nodiscard]] virtual Result AcquireStageSplitSet(const BindingSetDesc& desc,
                                                      const StageSplitBindingHint& hint,
                                                      Handle<BindingSet>& out) = 0;
    virtual void TrackSetSubmission(Handle<BindingSet> set, const SubmissionToken& token) = 0;
    virtual void CollectExpiredSets(uint64_t completedFrameIndex) = 0;
    virtual DescriptorCacheStats GetCacheStats() const = 0;
    virtual void Shutdown() = 0;
};

[[nodiscard]] Result CreateDescriptorCache(Device& device, std::unique_ptr<DescriptorCache>& out,
                                           const DescriptorCacheDesc& desc = {});
```

契约：

1. 缓存只复用不可变的 `BindingSet`（5.7）；命中条件为布局、资源句柄**含代际**、偏移与范围完全一致——底层资源销毁重建后即使哈希相同也不得命中旧集。
2. 推荐按**更新频率 + 着色器阶段**拆分 Set 槽位（如 Vertex 变换/实例数据与 Fragment 材质贴图分离），避免局部更新触发全量描述符重写。
3. 被提交引用的集须经 `TrackSetSubmission` 绑定 token，token 未完成前不得被 `CollectExpiredSets` 回收。
4. Vulkan 后端单个 `VkDescriptorPool` 返回 `VK_ERROR_OUT_OF_POOL_MEMORY` 时，缓存必须自动分配新池并把旧池挂入水位安全链表，不得向调用者报错。

**资源池（按描述签名复用 Buffer / Texture）：**

```cpp
struct ResourcePoolStats {
    uint64_t bufferHits, bufferMisses, textureHits, textureMisses;
    uint64_t idleBuffers, idleTextures, totalAllocatedBuffers, totalAllocatedTextures;
};

class ResourcePool {
public:
    virtual ~ResourcePool() = default;
    [[nodiscard]] virtual Result AcquireBuffer(const BufferDesc& desc, Handle<Buffer>& out) = 0;
    [[nodiscard]] virtual Result AcquireTexture(const TextureDesc& desc, Handle<Texture>& out) = 0;
    // 携带全部使用队列的 token 归还；所有 token 完成前不得被后续请求分配
    virtual void ReleaseBuffer(Handle<Buffer> buf, std::span<const SubmissionToken> uses) = 0;
    virtual void ReleaseTexture(Handle<Texture> tex, std::span<const SubmissionToken> uses) = 0;
    virtual void AdvanceFrame() = 0;                      // 推进帧计数，供冷资源判定
    virtual void TrimUnused(uint32_t maxIdleFrames) = 0;  // 帧边界回收冷资源以降低显存峰值
    virtual ResourcePoolStats GetStats() const = 0;
    virtual void Shutdown() = 0;
};

[[nodiscard]] Result CreateResourcePool(Device& device, std::unique_ptr<ResourcePool>& out);
```

契约：

1. 出池资源逻辑上视为全新占用：内容未定义（同 C-37），初始状态由调用者或自动屏障重置，禁止依赖上一使用者残留数据。
2. 复用判定必须逐队列检查 `Release*` 传入的全部 `SubmissionToken`，禁止按帧号相减推测完成。
3. 与 5.15 `TransientResourcePool` 的区别：`ResourcePool` 管理跨帧可复用的**独立**资源（不做内存别名，不需要 `Caps.memoryAliasing`）；帧内别名请使用 `TransientResourcePool`。

---

## 6. 接口契约矩阵

| 编号 | 契约 | 要求 | 验证方式 |
| --- | --- | --- | --- |
| C-01 | 渲染器不包含后端头文件 | 强制 | CI 正则扫描 + 编译隔离 |
| C-02 | 通用代码不调用 GetNativeHandle / QueryExtension / WrapNativeTexture | 强制 | CI 扫描 + 代码评审 |
| C-03 | 资源销毁必须延迟到 GPU 完成 | 强制 | Null 后端 + 提前回收检测断言 |
| C-04 | 自动屏障可关闭 | 强制 | 手动模式契约测试 |
| C-05 | 能力差异通过 Caps 查询 | 强制 | 回退路径测试 |
| C-06 | 上传在 Flush 提交完成前不假设可见 | 强制 | Debug 校验 + 时序测试 |
| C-07 | BindingSet 不可变 | 强制 | 接口无修改入口 + 评审 |
| C-08 | 多线程录制不共享 CommandList | 强制 | TSan 压测 |
| C-09 | 句柄代际递增，过期句柄可检测 | 强制 | Null 后端单测 |
| C-10 | CommandList 状态机可校验 | 强制 | 状态机单测 |
| C-11 | 自动/手动屏障混用规则明确 | 强制 | 混用负例测试 |
| C-12 | 后端特化代码可编译期隔离 | 推荐 | 目录白名单 + 编译开关 |
| C-13 | 视图不得超出源资源子资源范围 | 强制 | 创建期校验 |
| C-14 | Destroy 可重复调用；重复/过期句柄返回 `StaleHandle` 且不崩溃 | 强制 | 单测（double destroy/stale） |
| C-15 | 同一次 Submit 不得混用自动与手动 CommandList | 强制 | 提交期校验 |
| C-16 | 跨队列依赖必须通过 waitTokens 显式声明 | 强制 | 多队列契约测试 |
| C-17 | 回读必须在 ticket 完成后读取 | 强制 | 回读时序测试 |
| C-18 | 帧资源不得跨帧未完成复用 | 强制 | 帧循环压测 + Debug 校验 |
| C-19 | 帧内禁止 WaitIdle | 强制 | CI 扫描 renderer + 评审 |
| C-20 | Pipeline 缓存键稳定且可复现 | 推荐 | 缓存命中率测试 |
| C-21 | 查询结果必须在对应提交完成后读取 | 强制 | 查询时序测试 + Debug 校验 |
| C-22 | Compiling 状态的 Pipeline 不得绑定 | 强制 | 负例测试 + Debug 校验 |
| C-23 | 管线缓存 blob 不得跨后端/驱动/版本复用 | 强制 | 元数据校验 + 损坏注入测试 |
| C-24 | 统计快照非阻塞且不改变渲染结果 | 强制 | 开关对比测试 + 基准 |
| C-25 | 设备丢失后不得继续使用旧 Device/句柄（仅 WaitIdle/Shutdown/Destroy 释放路径除外） | 强制 | 模拟丢失测试 |
| C-26 | QueryPool 在飞行中不得调用 `ResetQueryPool`；`Device::Destroy` 按 4.1 提交水位延迟回收 | 强制 | 负例测试 + 水位回收测试 |
| C-27 | 延迟销毁按队列独立比较水位，禁止跨队列比较时间线值 | 强制 | 多队列回收单测 + 注入不同队列进度 |
| C-28 | Device 生命周期显式：`CreateDevice` 创建；`Shutdown` 只释放内部资源且幂等（重复调用返回 `Ok`），`unique_ptr` 由调用方 reset | 强制 | 退出路径测试 + 泄漏检测 |
| C-29 | 多采样解析的源/目标 sampleCount、格式与范围必须匹配 | 强制 | 创建期校验 + 负例测试 |
| C-30 | 动态状态（视口/裁剪/模板引用/混合常量）默认值确定：每次 `BeginRenderPass` 重置视口/裁剪为当前 `renderArea`，全部动态状态在 `Reset` 后复位 | 强制 | 状态默认值单测 |
| C-31 | 格式重解释视图必须落在 `allowedViewFormats` 内 | 强制 | 负例测试 |
| C-32 | SwapChain 的 `imageReady` 必须作为首个 `waitTokens` 且仅消费一次，`IsValid()` 为真，禁止重复提交及传入 `WaitForToken`/`BindlessHeap::Free`/`ReadbackManager::Register`/`UpdateLocalData`/`Present` | 强制 | 帧循环时序测试 + 误传/重复消费负例 |
| C-33 | Bindless 槽位复用必须等待 `Free` 传入的**全部队列** token 完成，代际校验必须生效 | 强制 | 槽位复用单测 + 过期索引负例 |
| C-34 | Bindless 更新必须满足 `bindlessUpdateAfterBind` 时序（为 `false` 时任意在飞提交引用期间禁止 `Write*`）；更新只对更新完成后录制的提交可见，禁止改写仍在飞读取的槽位；`bindlessPartiallyBound=false` 时未写槽位被采样必须 `ValidationFailed` | 强制 | 更新时序测试 + Debug 校验 |
| C-35 | 瞬态资源句柄归池所有，禁止 `Device::Destroy`，`EndFrame` 后必须失效 | 强制 | 负例测试 + 帧边界测试 |
| C-36 | 瞬态资源仅在寿命区间不重叠时共享内存；`firstUse/lastUse` 必须落在 `DeclarePasses` 声明的 `[1,passCount]` 内 | 强制 | 区间冲突单测 + `DeclarePasses` 越界负例 |
| C-37 | 别名资源不得依赖旧内容（首次使用禁止 `LoadOp::Load`） | 强制 | 负例测试 + Debug 校验 |
| C-38 | 瞬态池仅接受 `GpuOnly`，预算为硬上限，不得静默溢出 | 强制 | 参数负例 + 预算测试 |
| C-39 | 加速结构在任何 GPU 读取前必须存在前置构建并满足同队列顺序/屏障或跨队列 `waitTokens` 依赖；CPU 侧查询压缩尺寸前构建 token 必须已完成 | 强制 | 构建/引用时序测试 + Debug 校验 |
| C-40 | AS 的 `Build`/`Update` 模式必须与创建时 `allowUpdate` 一致，`Update` 不得改变几何类型、数量、各几何图元数及 TLAS 实例数；输入缓冲在对应构建完成前不得改写 | 强制 | 负例测试 + 参数校验 |
| C-41 | SBT 记录必须落在对应区域范围内，越界/错型组引用必须被拒绝；`Build` 后完整写入与重复 `Build` 必须返回 `InvalidState`；`UpdateLocalData` 仅在 `allowLocalDataUpdate=true` 且 `readyAfter` 完成后可用 | 强制 | 布局单测 + 越界/写入负例 |
| C-42 | `DispatchRays` 必须绑定匹配的 RT 管线与已 `Build` 的 SBT，区域索引不得越界 | 强制 | 绑定校验 + 负例测试 |
| C-43 | 网格着色管线必须声明 Mesh 阶段，workgroup 与输出上限不得超过 Caps | 强制 | 管线校验 + 负例测试 |
| C-44 | AS/SBT 的销毁与压缩必须遵循 token 水位，飞行中不得改写或复用 | 强制 | 多队列水位测试 + 注入滞后 |
| C-45 | Caps 完整性：关键容量（含默认值为 0 的 `maxBindingsPerSet`/`maxColorAttachments`）与对齐字段必须 `> 0`（`computeShader=false` 时 `maxComputeWorkgroupSize` 可为 0）、`supportedSampleCounts` 必须含 1x、`maxSamplerAnisotropy >= 1`、`maxDrawIndirectCount >= 1`；能力位与关联容量及前置能力必须一致（`multiDrawIndirectCount` 要求 `indirectDraw=true`；`bindless` 时 `maxBindingsPerSet >= 4`、`maxBindlessDescriptors > 0` 且四个分项容量至少一项 `> 0`，各 Bindless 上限均报告扣除保留 `slot=0` 后的最大可用容量，`bindlessUpdateAfterBind/PartiallyBound` 要求 `bindless=true`；`rayTracing` 时 `bufferDeviceAddress=true` 且 `maxRayRecursionDepth>=1`；`rayQuery` 时 `bufferDeviceAddress=true`；`rayTracingUpdate/Compaction` 要求 `rayTracing || rayQuery`；`rayTracingIndirect` 要求 `rayTracing=true`；`meshShader` 时 `maxMeshOutputVertices>=1`、`maxMeshOutputPrimitives>=1` 且 `maxMeshWorkgroupSize[0..2]>0`；`taskShader/meshShaderIndirect` 要求 `meshShader=true`；查询类能力与各自容量，`timestampAtBlit` 要求 `timestampQuery=true && copyQueue=true`）；`shaderLanguage != Unknown`；容量字段 `0` 表示不支持、`kUnlimited` 表示无限制（`maxTexture3DDimension == 0` 表示不支持 3D 纹理）；各上限字段（含 `maxBindlessDescriptors` 总和上限）必须在对应创建/录制校验中生效；不满足时 `CreateDevice` 返回 `InvalidState` | 强制 | Null 后端漏填负例 + 上限字段生效负例 + 逐后端 Caps 快照测试 |
| C-46 | `SubmissionToken` 为值语义，不持有裸指针；Device 记录已签发值，手工构造/未签发 token 被拒；`Submit` 不接受外部 `Fence*` 且不提供独立 `CreateFence`/`Destroy(Handle<Fence>)`，CPU 等待经 `Device::WaitForToken`；`Shutdown`/设备丢失后 `IsTokenComplete` 返回 false | 强制 | token 生命周期单测 + 悬垂注入 |
| C-47 | 录制/提交边界：`End` 只产出 IR，`Submit` 负责屏障插入与 finalize；提交期校验失败不得留下半更新全局状态表 | 强制 | Null IR 快照测试 + 注入提交失败 |
| C-48 | 同状态写后写/跨 Pass 写-读（`StorageWrite`、`StorageReadWrite`、加速结构写、`CopyDst`、`ResolveDst` 及 Pass 外清屏与后续 RenderPass）必须发射执行/内存/UAV 屏障，不得以状态相等为由省略；RenderPass 内附件连续写不得插入屏障 | 强制 | D3D12/Vulkan 屏障序列断言 + 负例 |
| C-49 | 光追组：RayGen/Miss/Callable 必须提供 `shader`，Hit 组不得提供；`RayTracingPipelineDesc.layout` 使用 `Handle<PipelineLayout>`；Compact 目标必须提供 `compactSource` | 强制 | 管线创建负例 + 描述校验 |
| C-50 | Bindless ABI 固定为 4 数组、按类型独立索引；每专用 Bindless `BindingLayout` 仅含一个 `BindlessTable`（多堆走不同 `setSlot`），`SetBindlessHeap` 以基址绑定并占用 4 个连续槽位；跨堆/跨类型索引按固定顺序拒绝 | 强制 | 着色器 ABI 快照 + 多堆负例 |
| C-51 | 格式与对齐：块尺寸/块字节数经 `GetFormatInfo` 查询；`optimal*Alignment` 不得用于合法性硬校验；`min*Alignment`（含 `minBufferCopyOffsetAlignment`/`minBufferCopyRowPitchAlignment`）与拷贝块对齐为硬性要求 | 强制 | 上传/拷贝负例 + 格式表驱动测试 |
| C-52 | SwapChain 必须经 `Device::CreateSwapChain` 由后端创建并交由 Device 拥有；`Present` 前须在 RenderPass 外调用 `PrepareForPresent`（自动模式插入 `→ Present` 转换，手动模式配套显式屏障）；`AcquireNextImage`/`Present` 统一返回 `SwapChainOutOfDate`；不支持的 `PresentMode` 返回 `Unsupported` | 强制 | `CreateSwapChain` 参数校验 + PrepareForPresent 与 Resize/OutOfDate 注入 |
| C-53 | 只读深度/模板附件必须显式 `readOnly=true`，其 `loadOp` 必须为 `LoadOp::Load`、`storeOp` 必须为 `StoreOp::Store`（禁止 `Clear`/`DontCare`）且 `resolveView` 必须为空，Pass 内按 `DepthRead` 处理且禁止深度写与模板写；颜色附件设置 `readOnly` 必须被拒 | 强制 | 只读深度/模板负例 + Debug 校验 |
| C-54 | 深度/模板的上传、回读、拷贝、解析与采样视图必须显式 `aspect`；非深度模板格式只能为 `All`；组合深度/模板格式渲染附件须用 `All`，而采样视图、上传、回读及缓冲↔纹理拷贝禁止使用 `All`；`aspect` 必须落在源/目标格式包含的平面内，尺寸与对齐按 `GetFormatInfo(format, aspect)` 推导 | 强制 | 平面选择负例 + 组合深度/模板 `All` 拒绝负例 + 格式表驱动测试 |
| C-55 | `Device::MapBuffer`/`UnmapBuffer` 仅允许 `MemoryType::Upload` 缓冲，禁止重复映射与跨在飞 GPU 读取区间写入，`UnmapBuffer` 时及持久映射下于 `Submit` 时均保证写入对 GPU 可见 | 强制 | Upload 缓冲映射/持久映射/重复映射/非 Upload 拒绝负例与可见性测试 |

---

## 7. 验收标准

### 7.1 功能验收

- 渲染器通用模块切换 Vulkan/D3D12 后端时，仅修改初始化与平台适配层。
- 渲染器源码中搜索不到 `Vk*`、`ID3D12*`、`MTL*` 原生类型。
- 连续创建/销毁大量资源无 GPU 崩溃、无悬空句柄访问。
- 自动屏障模式下，Debug 验证层无状态错误；手动模式下专家路径可复现。
- 多线程录制命令列表压力测试通过，提交结果确定。
- 上传管理器在提交前批量插入，无同步阻塞式逐资源上传。
- 能力查询驱动至少一条回退路径（如无 Compute 时 Fragment 回退）。
- 视图（BufferView/TextureView）在源资源销毁后立即失效，访问返回 `StaleHandle`。
- 回读在 ticket 完成前返回 `NotReady`，完成后数据与 GPU 内容一致。
- 跨队列提交通过 `waitTokens` 建立依赖，无数据竞争与画面错误。
- 异步管线在 `Compiling` 期间禁止绑定，`WaitPipelineReady` 后状态为 `Ready`；失败时状态为 `Failed` 且诊断可读。
- 时间戳查询结果单调、遮挡查询结果与 GPU 实际通过样本一致；结果在对应 `SubmissionToken` 完成前不可读。
- `Stats` 开启/关闭时渲染输出逐像素一致；累计计数在相同输入下可复现。
- 管线缓存 blob 损坏、截断、跨后端或跨驱动时被拒绝，并以空缓存继续运行。
- 模拟设备丢失后，旧 Device 的创建/提交/查询返回 `DeviceLost`（释放路径 `WaitIdle`/`Shutdown`/`Destroy` 除外），按 4.15 协议可重建并恢复渲染。
- 适配器枚举可返回至少一个可用适配器；`CreateDevice` 失败时不残留全局状态；`WaitIdle` + `Shutdown` 后无原生对象泄漏。
- MSAA 场景下 `resolveView` 解析结果与直接 `ResolveTexture` 逐像素一致；不匹配的解析配置被拒绝。
- 多队列场景中，资源销毁后在所有队列都完成前不会被回收；人为让某队列滞后时回收被正确阻止。
- Bindless 场景：槽位释放后未完成前不复用；`updateAfterBind` 关闭时存在未完成在飞提交引用该堆期间写入被拒绝；开启时更新无可见性错误。
- 瞬态池场景：重叠区间不共享内存、非重叠区间可共享；跨帧复用无竞争；预算超限显式失败而不是溢出。
- 光追场景：BLAS/TLAS 构建后 dispatch 结果正确；未完成构建即引用被 Debug 层拒绝；`Update` 模式保持实例数据正确；压缩后内容一致、占用下降。
- SBT：多条 raygen/miss/hit 记录按索引正确分发；越界索引与错型组在录制期被拒绝。
- 网格着色：含 Task/Mesh 阶段的管线输出与等价顶点管线逐像素一致；超上限配置被拒绝。
- Caps 完整性：故意漏填关键容量/对齐字段/`shaderLanguage` 的 Null 后端必须 `CreateDevice` 失败；能力位与关联容量不一致同样失败；`kUnlimited` 与 `0` 的语义在全部容量字段上一致。
- Token 值语义：`SubmissionToken` 可安全跨帧保存与拷贝；Device Shutdown 或设备丢失后 `IsTokenComplete` 返回 false，无悬垂访问；`WaitForToken` 在有限超时内返回并可被多线程并发调用。
- 录制/提交边界：`End` 后的 IR 可被 Null 后端快照并重放；提交期注入校验失败后全局状态表保持提交前状态。
- 写后写屏障：连续 `StorageWrite`/`StorageReadWrite`/AS 写、`CopyDst`/`ResolveDst` 及跨 Pass 清屏后附件读写时屏障序列包含执行/内存/UAV 屏障；RenderPass 内附件连续写不插入屏障；只读连续使用时无冗余屏障。
- 光追组：RayGen/Miss/Callable 未提供 `shader` 时必须被拒；Hit 组携带 `shader` 时被拒；Compact 目标缺少 `compactSource` 时被拒。
- Bindless ABI：4 数组固定顺序与按类型独立索引在着色器中可寻址；每专用 Bindless `BindingLayout` 仅含一个 `BindlessTable`，同一管线多个 Bindless 堆通过不同 `setSlot` 正确绑定；跨堆索引被拒。
- 格式与对齐：`GetFormatInfo` 覆盖全部压缩/深度格式；满足 `minBufferCopy*Alignment` 与块对齐但低于 `optimal*Alignment` 的"非最优但合法"拷贝成功；不满足 `minBufferCopy*Alignment` 或块尺寸硬性要求的拷贝被拒。
- SwapChain：经 `Device::CreateSwapChain` 创建后可正常运行；`PrepareForPresent` 正确闭合自动/手动呈现转换；`AcquireNextImage`/`Present` 的 `OutOfDate` 路径可恢复；`Mailbox` 不支持时返回 `Unsupported` 而非静默降级。
- Upload 缓冲映射：`Device::MapBuffer`/`UnmapBuffer` 仅接受 `MemoryType::Upload` 缓冲，拒绝 `GpuOnly`/`Readback` 与重复映射，写入数据在提交后 GPU 可见。
- 只读深度/模板：`readOnly=true` 的深度/模板附件在 Pass 内按 `DepthRead` 处理，`loadOp != LoadOp::Load`、`storeOp != StoreOp::Store`、带 `resolveView`、`depthWrite=true` 或启用的模板写入均被拒绝；颜色附件设置 `readOnly` 被拒绝。
- 深度/模板上传、回读、拷贝、解析与采样：`aspect` 选择正确平面；非深度模板格式设置非 `All` 被拒绝；组合深度/模板格式以 `All` 做采样视图、上传、回读或缓冲↔纹理拷贝被拒绝。
- 间接计数绘制与异步缓冲回读（v1.4）：`DrawIndexedIndirectCount` 在 `Caps.multiDrawIndirectCount=true` 时按 `countBuffer` 精确执行紧凑间接绘制并在非 4B 对齐/缺 `Indirect` 用途/无索引缓冲时被拒绝；`ReadbackDesc::srcBuffer` 异步缓冲回读经 `Enqueue → Submit → Register → WaitFor` 返回准确字节且未完成前返回 `NotReady`。

### 7.2 契约与 CI 验收

| 编号 | 检查项 | 通过标准 |
| --- | --- | --- |
| T-01 | CI 规则：renderer 通用模块禁止出现 `Vk*`、`ID3D12*`、`MTL*`、`GetNativeHandle`、`QueryExtension`、`WrapNativeTexture`、`WaitIdle` | 命中即构建失败；平台适配层白名单例外且需评审 |
| T-02 | Null 后端运行完整 RHI 契约测试 | 句柄代际、double destroy、过期句柄、CommandList 状态机、Submit 顺序全部通过 |
| T-03 | 多线程压力测试 | N 线程 × M 个 CommandList × K 帧，TSan/ASan 通过，提交结果确定 |
| T-04 | 自动屏障测试 | Debug 验证层无状态错误；手动模式可复现；自动/手动混用按契约报错 |
| T-05 | Upload 测试 | Flush 前使用资源必须报错；Flush 后提交完成前不得假设可见；暂存内存无泄漏 |
| T-06 | 延迟销毁测试 | 连续创建/销毁大量资源，无 GPU 崩溃、无悬空句柄、无提前回收 |
| T-07 | 回退路径测试 | `Caps.computeShader=false` 时 Fragment 回退路径可运行 |
| T-08 | 视图测试 | 越界子资源、类型不兼容格式、源资源销毁后访问均被拒绝 |
| T-09 | 回读测试 | 纹理与缓冲回读均按 `ticket.stagingBuffer`/`ticket.bufferOffset` 定位；未完成读取返回 `NotReady`；完成后内容一致；staging 复用冲突被检出 |
| T-10 | 多队列测试 | 缺少 `waitTokens` 的跨队列依赖被 Debug 层告警；补齐后结果正确 |
| T-11 | 帧模型测试 | N 帧并行无跨帧资源竞争；swapchain 重建（Resize）无泄漏、无旧图像使用 |
| T-12 | 缓存测试 | 相同 PipelineDesc 仅创建一次底层对象；淘汰后不影响在用 Pipeline |
| T-13 | 查询测试 | 未完成读取 `available=false`；完成后时间戳/遮挡值正确；飞行中重置被拒绝 |
| T-14 | 异步管线测试 | 相同描述只编译一次；Compiling 绑定被拒绝；Failed 可诊断且可销毁 |
| T-15 | 缓存持久化测试 | blob 往返命中率提升；损坏/截断/跨版本 blob 被拒绝且不崩溃 |
| T-16 | 设备丢失测试 | 注入丢失后所有创建/提交/查询返回 `DeviceLost`（释放路径 `WaitIdle`/`Shutdown`/`Destroy` 除外）；按协议重建后渲染恢复；无旧句柄访问 |
| T-17 | 统计测试 | 开关统计渲染结果一致；计数可复现；`ResetStats` 语义正确；无热路径分配 |
| T-18 | 设备创建/销毁测试 | 枚举成功；`CreateDevice` 失败无残留；`WaitIdle`+`Shutdown` 幂等且无泄漏；重复 `Shutdown` 返回 `Ok`，首次成功后其余旧句柄相关调用返回 `InvalidState` |
| T-19 | 多队列水位测试 | 每队列独立进度下资源不被提前回收；单队列完成不触发回收 |
| T-20 | MSAA 解析测试 | `resolveView` 与 `ResolveTexture` 结果一致；sampleCount/格式/范围不匹配被拒绝 |
| T-21 | 动态状态测试 | 未设置时取文档默认值；每次 `BeginRenderPass` 自动重置视口/裁剪为当前 `renderArea`；`Reset` 后全部复位且不跨 `Reset` 残留 |
| T-22 | Bindless 分配/释放测试 | 分项容量准确；耗尽返回 `OutOfMemory`；`Free` 后槽位在 token 完成前不复用；代际校验拒绝过期索引 |
| T-23 | Bindless 更新时序测试 | `bindlessUpdateAfterBind=false` 时存在未完成在飞提交引用该堆期间写入被拒；`=true` 时更新生效且无可见性错误；`bindlessPartiallyBound=false` 时未写槽位采样被拒 |
| T-24 | 瞬态别名正确性测试 | `DeclarePasses` 后区间不重叠共享内存、重叠分配独立内存；跨 pass 区间可申请；越界/未声明被拒；跨帧复用无数据竞争；`LoadOp::Load` 被拒 |
| T-25 | 瞬态池生命周期/预算测试 | 句柄 `EndFrame` 后 `StaleHandle`；`Destroy` 返回 `ValidationFailed`；超预算返回 `OutOfMemory` |
| T-26 | 加速结构构建/更新测试 | `Build` 后 dispatch 结果正确；`Update` 保持几何约束；缺少前置构建或跨队列 `waitTokens` 依赖的引用被拒；输入缓冲在构建完成前改写被拒；压缩目标按 `GetAccelerationStructureCompactedSize` 创建、大小下降且内容一致 |
| T-27 | SBT 布局测试 | 区域不重叠且对齐满足；越界/错型组写入被拒；`Build` 后完整写入与重复 `Build` 被拒；`UpdateLocalData` 仅在允许时可用且不重建整表；总记录数超 `Caps.maxSbtRecords` 被拒；多记录分发索引正确 |
| T-28 | 光追 dispatch 测试 | 绑定缺失/管线不匹配/SBT 未 `Build` 被拒；递归深度与 payload 超限被拒；间接 dispatch 与直接一致 |
| T-29 | 网格着色测试 | Task/Mesh 管线可用；输出上限与 workgroup 校验生效；与顶点管线结果一致 |
| T-30 | Caps 完整性与哨兵测试 | 漏填关键容量/对齐/`shaderLanguage` 的后端 `CreateDevice` 返回 `InvalidState`；能力位与关联容量不一致（如 `rayTracing=true` 但 `maxRayRecursionDepth=0`）同样失败；`0`/`kUnlimited` 逐字段断言；`GetFormatInfo` 全格式表一致 |
| T-31 | Token 生命周期测试 | token 跨帧保存无悬垂；Shutdown/设备丢失后 `IsTokenComplete=false`；手工构造 token 被拒；`WaitForToken` 在规定超时返回 `Timeout`、Shutdown 后返回 `InvalidState` |
| T-32 | 录制/提交边界测试 | IR 快照可重放；提交期注入失败后全局状态表回滚；push constant 在 `End` 后仍有效 |
| T-33 | 写后写/UAV 屏障测试 | 连续 `StorageWrite`/`StorageReadWrite`/AS 写、`CopyDst`/`ResolveDst` 及跨 Pass 清屏后附件读写发射执行/内存/UAV 屏障；只读连续使用无冗余屏障；RenderPass 内无附件屏障；手动模式不被偷偷插入 |
| T-34 | 光追组与布局测试 | RayGen/Miss/Callable 缺 `shader` 被拒；Hit 组携带 `shader` 被拒；RT 管线 layout 句柄校验；Compact 缺 `compactSource` 被拒 |
| T-35 | Bindless ABI/多堆测试 | 4 数组顺序与索引空间固定；每专用布局单 `BindlessTable`、多堆走不同 `setSlot` 绑定；跨堆/跨类型索引被拒；`Free` 多 token 生效 |
| T-36 | 格式对齐测试 | 满足 `minBufferCopy*Alignment` 与块对齐但非最优的拷贝成功；未按 `minBufferCopy*Alignment`/块尺寸/4 字节对齐的拷贝被拒；`optimal*` 不参与硬校验 |
| T-37 | SwapChain 创建与呈现测试 | `Device::CreateSwapChain` 非法参数/空 `nativeSurface` 被拒；`PrepareForPresent` 在 RenderPass 内调用被拒且自动/手动呈现转换正确；`Acquire`/`Present` 的 `OutOfDate` 可恢复；不支持的 `PresentMode` 返回 `Unsupported` |
| T-38 | 只读深度/模板附件测试 | `readOnly=true` 且 `loadOp == Load`、`storeOp == Store`、无 `resolveView`、无深度/模板写时通过；`Clear`/`DontCare`、带 `resolveView`、`depthWrite=true`、模板写入或颜色附件 `readOnly` 均被拒 |
| T-39 | 深度/模板 aspect 测试 | `aspect` 为 `DepthOnly/StencilOnly` 时按 `GetFormatInfo(format, aspect)` 只读写对应平面；非深度模板格式设置非 `All` 被拒；组合深度/模板格式以 `All` 做采样/上传/回读/缓冲↔纹理拷贝被拒 |
| T-40 | Upload 缓冲映射测试 | `MapBuffer` 拒绝 `GpuOnly`/`Readback` 与重复映射；`UnmapBuffer` 后及持久映射状态下于 `Submit` 时提交，GPU 读取结果均与 CPU 写入一致 |

### 7.3 性能验收

| 指标 | 定义 | 目标 |
| --- | --- | --- |
| 上传批次数 | 每帧 `Flush` 次数与 Copy 命令数 | 不随绘制对象数线性增长（批处理有效） |
| Pipeline 缓存命中率 | 命中次数 / `CreatePipeline` 调用次数 | 稳态帧 ≥ 95% |
| CommandList 池复用率 | 复用次数 / 总获取次数 | 稳态帧 100%（无帧内新建） |
| 屏障插入数量 | 每帧自动屏障条数 | 与资源状态切换次数相当，无冗余相邻同状态屏障 |
| 帧 CPU 录制耗时 | 每帧录制阶段耗时 | 有基线记录；受控快路径可对比 |
| 显存峰值 | 资源 + 暂存 + 回读池峰值 | 有预算；超预算可观测并告警 |
| 异步编译吞吐 | 后台完成的管线数 / 占用线程数 | 不阻塞渲染线程；关键管线首帧可用 |
| 查询开销 | 每 Pass 时间戳对相对帧时间 | 成对时间戳开销可忽略；无逐 Draw 查询 |
| 统计开销 | 开启统计的帧时间增量 | 不超过约定阈值（M7 基准确认） |
| 缓存加载耗时 | `SetPipelineCacheBlob` 到首帧 | 有预算；超时降级为空缓存并告警 |
| AS 构建频率/耗时 | 每帧 BLAS/TLAS 构建次数与 GPU 耗时 | 静态几何不重复构建；稳态帧构建次数低于约定阈值 |
| SBT 重建次数 | 每帧 SBT 创建/`Build` 次数 | 稳态帧为 0（复用已构建 SBT） |
| 光追 dispatch CPU 开销 | 每次 `DispatchRays` 的录制开销 | 与场景实例数无关，仅与 dispatch 维度相关 |

- 指标必须通过可开关的 `Stats` 接口导出，Release 下零成本或近零成本。
- 性能关键路径有基准与阈值；受控快路径可关闭并可对比。
- 基准固定硬件、驱动、分辨率与场景；结果记录在 CI 产物中，回归超过约定比例即告警。

### 7.4 测试矩阵

| 能力 | Null 后端 | Vulkan | D3D12 | Metal | 说明 |
| --- | --- | --- | --- | --- | --- |
| 句柄/生命周期契约 | 必测 | 抽测 | 抽测 | 抽测 | Null 覆盖全部错误分支 |
| 状态机与参数校验 | 必测 | 抽测 | 抽测 | 抽测 | 负例优先 |
| 自动屏障 | 必测 | 必测 | 必测 | 必测 | 验证层无错误 |
| 手动屏障 | 必测 | 必测 | 必测 | 必测 | 专家路径 |
| 上传/回读 | 必测 | 必测 | 必测 | 必测 | 纹理与缓冲（`ReadbackDesc::srcBuffer`）数据一致性比对 |
| 多线程录制 | 必测 | 必测 | 必测 | 必测 | TSan/ASan |
| 多队列 | 必测 | 必测 | 必测 | 抽测 | Metal 单队列模型按 Caps 降级 |
| SwapChain | 桩实现 | 必测 | 必测 | 必测 | 平台相关 |
| Bindless | 必测 | 必测（支持时） | 必测（支持时） | 必测（支持时） | `Caps.bindless` 为真时；覆盖 `updateAfterBind` 两路径 |
| 查询池 | 必测 | 必测 | 必测 | 必测 | 时间戳/遮挡按 Caps 跳过 |
| 异步管线 | 必测 | 必测 | 必测 | 抽测 | 线程池模拟也算通过 |
| Stats | 必测 | 抽测 | 抽测 | 抽测 | 开关一致性 |
| 缓存持久化 | 必测 | 必测 | 必测 | 抽测 | 支持时验证往返 |
| 设备丢失恢复 | 必测（注入） | 必测（模拟） | 必测（模拟） | 抽测（模拟） | 不要求真实 GPU 挂起 |
| 设备创建/适配器 | 必测 | 必测 | 必测 | 必测 | 枚举 + 创建 + 销毁 + 失败回滚 |
| MSAA 解析 | 桩实现 | 必测 | 必测 | 必测 | 隐式与显式解析逐像素比对 |
| 动态状态 | 必测 | 抽测 | 抽测 | 抽测 | 默认值与 `Reset` 复位 |
| 瞬态资源/别名 | 必测（桩分配） | 必测 | 必测 | 抽测 | 区间冲突、跨帧复用、预算上限 |
| 加速结构 | 必测（模拟） | 必测（支持时） | 必测（支持时） | 不适用 | 本版本不实现 Metal 光追，`Caps.rayTracing=false` |
| 光追 dispatch | 必测（模拟） | 必测（支持时） | 必测（支持时） | 不适用 | 同上 |
| 网格着色 | 必测（模拟） | 必测（支持时） | 必测（支持时） | 不适用 | 本版本不接入 Metal 网格着色；其他后端 `Caps.meshShader` 为真时含 Task 阶段 |
| 间接计数绘制（v1.4） | 必测（负例与契约） | 必测（支持时） | 必测（支持时） | 抽测 | `Caps.multiDrawIndirectCount` 为真时验证 `DrawIndexedIndirectCount`（Core/`*KHR` 回退）与 `countBuffer` 校验 |

> Metal 为可选后端：按 `Caps` 抽测；光追与网格着色在本版本均不实现（`Caps.rayTracing=false`、`Caps.meshShader=false`），**不作为 M9 的退出条件**，其存在用于验证接口的后端中立性。

---

## 8. 里程碑

| 阶段 | 内容 | 退出条件 |
| --- | --- | --- |
| M1 | 定义 Adapter、DeviceDesc、CreateDevice/Shutdown、Device、Buffer、Texture、CommandList、Queue、Fence 核心接口；落地句柄代际、Result、状态机与契约测试骨架 | 接口评审通过；Null 后端可创建/销毁全部核心对象；T-02 前半、T-18 通过（**已达成**） |
| M2 | 实现 Null 后端 + 单后端（Vulkan 或 D3D12）最小绘制闭环；补齐 MSAA 解析与动态状态 | 4.11 闭环跑通；画面正确；T-01 生效；T-20/T-21 通过（**已达成**） |
| M3 | 延迟销毁水位协议、CollectGarbage、自动屏障两阶段模型、UploadManager 批处理 | T-04/T-05/T-06 通过；屏障数量可观测（**已达成**） |
| M4 | PipelineLayout、BindingLayout、BindingSet、TextureView/BufferView、Caps、Debug 标签；接入 CI 原生类型检查 | T-08 通过；CI 规则全量生效；渲染器零原生类型（**已达成**） |
| M5 | 第二后端接入，验证渲染器零修改；运行跨后端契约测试 | 仅改初始化与平台层即可切换；T-07/T-10 通过（**已达成：Null + Vulkan**） |
| M6 | 多线程录制、帧模型与池化、ReadbackManager、Bindless 索引方案验证；补齐性能基准 | T-03/T-09/T-11/T-12 通过；7.3 指标有基线（**已达成**） |
| M7 | 查询池与 Stats、异步管线编译、管线缓存持久化、设备丢失恢复 | T-13～T-17 通过；异步编译不阻塞渲染线程；M6 基线不退化（**已达成**） |
| M8 | BindlessHeap、TransientResourcePool（帧内别名）、Caps 分项容量与更新时序 | T-22～T-25 通过；C-33～C-38 生效；显存峰值相对 M6 基线有可量化收益或至少不退化（**已达成**） |
| M9 | AccelerationStructure（BLAS/TLAS 构建/更新/压缩）、ShaderBindingTable、RayTracingPipeline 与 `DispatchRays`、网格着色管线 | T-26～T-40 通过；C-39～C-55 生效；至少一个后端可用，另一后端按 Caps 回退到顶点管线/关闭光追（**已达成：Null + Vulkan**） |

里程碑依赖：M2 依赖 M1 的接口稳定，且**必须在 M2 编码前冻结录制/提交边界（C-47）与 token 值语义（C-46）**，否则最小闭环与延迟销毁需返工；M4 的视图对象必须在 M2 前完成设计冻结；M5 前必须完成 M3 的延迟销毁；M7 的异步编译依赖 M4 的管线缓存键，查询与统计依赖 M3 的提交水位；M8 依赖 M3 的逐队列水位与 M4 的绑定模型；M9 依赖 M3 的 token 水位、M4 的绑定模型与 M6 的帧模型，AS/SBT 的回收复用 4.1 的延迟销毁协议。

准入约束：C-45～C-55 与 T-30～T-40 作为 M9 的强制准入检查；适配器与设备生命周期（C-28/T-18）、MSAA 解析与动态状态（C-29/C-30/T-20/T-21）、逐队列水位（C-27/T-19）分别随 M1、M2、M3 验收落地。

---

## 9. 风险与对策

| 风险 | 影响 | 对策 |
| --- | --- | --- |
| 抽象泄漏导致渲染器仍依赖后端 | 多后端目标失效 | 契约矩阵 + CI 检查原生类型 + 平台层白名单 |
| 自动屏障错误或过度保守 | 画面错误或性能下降 | Debug 验证 + 手动模式逃生通道 + 两阶段模型可观测 + 屏障计数 |
| 过度封装损失性能 | 帧时间上升 | 受控快路径 + 性能基准 + 指标可观测 |
| 多线程资源竞争 | 崩溃/随机画面错误 | 句柄代际 + 延迟回收 + 线程安全矩阵 + 状态表分片/加锁 + TSan |
| 后端能力差异导致分支爆炸 | 维护成本上升 | Caps 查询 + 明确回退路径 + QueryFormatSupport |
| GetNativeHandle 滥用 | 抽象边界失效 | 编译期隔离 + 目录白名单 + 代码评审约束 |
| 延迟销毁回收滞后 | 显存峰值上升 | CollectGarbage 由帧边界驱动 + 回收池水位可观测 + 显存预算告警 |
| 上传可见性误用 | 随机花屏/读到旧数据 | Flush 契约 + Debug 校验 + 提交完成 token 保证 |
| 视图与子资源越界 | 未定义行为/驱动崩溃 | 创建期范围校验 + Debug 断言 |
| 回读同步阻塞主线程 | 帧率抖动 | ticket 机制 + N 帧延迟回读 + 禁止主线程 Wait |
| 混用自动/手动屏障 | 屏障缺失或重复 | 单次 Submit 禁止混用 + Debug 报错 |
| 帧资源跨帧复用 | 撕裂、闪烁、竞争 | 帧池按帧 token 完成性回收 + Debug 追踪 |
| 异步编译抢占渲染线程 | 帧时间抖动、卡顿 | 限制后台并发 + 关键管线同步编译 + 编译耗时基准 |
| 查询未就绪即读取 | 读到 0 或旧值 | `available` 标志 + token 完成后读取 + Debug 校验 |
| 查询池飞行中重置 | 未定义行为/驱动错误 | Debug 拒绝 + 帧环形池隔离 |
| 缓存 blob 损坏或跨版本复用 | 崩溃或错误管线 | 元数据校验 + 魔数/长度校验 + 失败降级空缓存 |
| 统计影响热路径或不可复现 | 性能下降、数据失真 | 仅原子计数 + 开关一致性测试 + 可复现性测试 |
| 设备丢失后重建风暴 | CPU 占满、无法恢复 | 退避 + 重试上限 + 遥测告警 + 降级路径 |
| 跨队列时间线值误比较 | 提前回收、GPU 崩溃或画面损坏 | 逐队列水位 + C-27/T-19 + 代码评审禁止跨队列比较 |
| 设备销毁顺序错误 | 资源泄漏、退出崩溃 | `WaitIdle` → `Shutdown` 固定顺序 + T-18 泄漏检测 |
| MSAA 解析配置错误 | 画面错误或驱动校验失败 | 创建期校验 sampleCount/格式/范围 + T-20 逐像素比对 |
| 只读深度附件未声明 | 深度附件被隐式写入或验证层报错 | `readOnly` 显式建模 + C-53/T-38 |
| 深度/模板平面选择错误 | 读到错误平面或验证失败 | 显式 `aspect` + C-54/T-39 |
| Bindless 槽位提前复用 | 读到错误资源/花屏 | `Free` 强制多 token + 逐队列 token 水位 + C-33/T-22 |
| Caps 漏填或哨兵语义漂移 | 静默放行非法调用、跨后端行为不一致 | 能力位默认 false + `kUnlimited` 统一 + CreateDevice 完整性校验 + C-45/T-30 |
| Token 悬垂或误判完成 | 释放仍在使用的资源、崩溃 | 值语义 token + `IsTokenComplete` + Shutdown/设备丢失即失效 + C-46/T-31 |
| IR finalize 在提交期引入 CPU 峰值 | 提交卡顿、帧时间抖动 | IR 预校验 + 分片状态表 + 提交期预算观测 + C-47/T-32 |
| Bindless ABI 被后端私自调整 | 着色器索引错乱、跨后端不一致 | 4 数组固定顺序 + ABI 版本冻结 + C-50/T-35 |
| SBT 每帧局部数据只能整表重建 | 光追帧开销上升 | `allowLocalDataUpdate` + `UpdateLocalData` + 稳态重建次数指标 |
| 提交期校验失败留下半更新状态 | 后续帧随机错误 | 先校验后写表 + 失败回滚 + C-47/T-32 |
| `Shutdown` 与对象析构混淆 | 重复释放或泄漏 | 明确 Shutdown 只释放内部资源、调用方 reset + C-28/T-18 |
| Bindless 更新时序错误 | 描述符撕裂/可见性错误 | 两路径显式化 + Debug 校验 + T-23 |
| 瞬态区间声明错误 | 别名覆盖仍在使用的数据 | 区间重叠不共享 + Debug 使用记录告警 + T-24 |
| 别名资源残留依赖 | 首帧画面脏数据 | 强制 `Undefined` + 禁止 `LoadOp::Load` + C-37 |
| AS 未构建完成即被引用 | 读取未定义数据/驱动崩溃 | token 水位校验 + Debug 拦截 + C-39/T-26 |
| AS `Update` 改变几何结构 | 驱动校验失败或错误结果 | 创建时冻结几何约束 + 负例测试 + C-40 |
| scratch 与 AS 内存膨胀 | 显存峰值上升 | 内部 scratch 池按 token 回收 + `GetAccelerationStructureBuildSizes` 可观测 |
| SBT 布局/索引错误 | 命中错误着色器或越界读取 | RHI 计算布局 + 写入/分发双向校验 + C-41/T-27 |
| 光追递归/负载超限 | 驱动拒绝或 GPU 挂起 | Caps 上限 + 创建期校验 + T-28 |
| 网格输出超限 | 编译失败或运行时截断 | Caps 上限 + 管线/着色器校验 + T-29 |
| 后端光追/网格能力差异 | 扩展路径不可用 | Caps 分项 + 明确回退（顶点管线/关闭光追） |

---

## 10. 决策记录与遗留问题

### 10.1 架构与接口决策记录（Q-01～Q-165）

| 编号 | 问题 | 决策 | 落地 |
| --- | --- | --- | --- |
| Q-01 | 常量缓冲是否统一为 Buffer + offset/size，还是强制 BufferView | 统一 Buffer + 范围；BufferView 仅用于结构化/纹素缓冲 | 已冻结（5.7、5.10） |
| Q-02 | 是否在 M2 前冻结 TextureView | 冻结；避免 D3D12/Metal 接入返工 | 已冻结 |
| Q-03 | Pipeline 是否允许异步/惰性编译 | 提供 `CreatePipelineAsync` + `GetPipelineStatus` + `WaitPipelineReady`；同步接口保持阻塞语义 | v0.4（5.2、5.8、4.13） |
| Q-04 | 是否引入瞬态资源与内存别名 | v0.5 仅保留 `Caps.memoryAliasing` 与帧池；别名规划延后 | 延后 v0.6 |
| Q-05 | Bindless 使用统一句柄索引还是后端原生描述符 | 统一 32 位 `BindlessIndex.slot`（着色器可见）+ RHI 内部映射；接口细节延后 | 方案冻结，接口 v0.6 |
| Q-06 | RenderPass 是否与 dynamic rendering 统一 | 统一为 `RenderPassDesc`，后端按 `Caps.dynamicRendering` 选择实现 | 已冻结 |
| Q-07 | 是否提供 C ABI 绑定层 | 不提供；保持纯虚类，便于后续生成 | 长期不纳入 |
| Q-08 | 多 GPU / 设备组是否纳入 | 不纳入；`Handle::deviceId` 已预留扩展空间 | 长期不纳入 |
| Q-09 | 错误码是否允许追加 | 允许尾部追加，禁止重排既有值 | 已冻结 |
| Q-10 | 是否暴露统计接口 `Stats` | 独立 `Stats` 接口，DebugLayer 不再承担统计 | v0.4（5.13） |
| Q-11 | 延迟销毁的水位如何比较 | 按队列分别记录 `target[q]` 并逐队列比较；禁止跨队列 min/max | v0.5（4.1、C-27） |
| Q-12 | 适配器枚举与设备创建是否纳入接口 | 纳入 `EnumerateAdapters` + `DeviceDesc` + `CreateDevice`；Device 显式 `Shutdown` | v0.5（5.0、5.2） |
| Q-13 | MSAA 解析放在 RenderPass 内还是独立命令 | 两者都支持：`resolveView` 隐式解析（对 tile GPU 友好），`ResolveTexture` 用于 Pass 外显式解析 | v0.5（5.3、5.10） |
| Q-14 | `ShaderStage` 是否统一按位掩码 | 拆分为 `ShaderStage`（单值）与 `ShaderStageFlags`（位掩码），禁止混用 | v0.5（5.1、5.8） |
| Q-15 | Bindless 索引如何编码 | 着色器只接收 32 位 slot；CPU 侧附带 generation 做过期校验 | v0.6（5.14、4.16） |
| Q-16 | Bindless 槽位何时可复用 | `Free` 必须携带**全部使用队列**的最后 token；逐队列水位回收（v0.9 扩展为多 token） | v0.6/v0.9（5.14、C-33） |
| Q-17 | 描述符更新策略 | 优先 `bindlessUpdateAfterBind`；不支持时提交前批量合并更新 | v0.6（4.16、C-34） |
| Q-18 | 瞬态资源区间由谁给出 | 渲染器给 `[firstUse, lastUse]`；RHI 只做池化、别名屏障与回收 | v0.6（5.15、4.17） |
| Q-19 | 光追是否纳入 RHI | 纳入：独立 `AccelerationStructure`/`ShaderBindingTable`/`RayTracingPipeline`，由 Caps 开启 | v0.7（5.16～5.18） |
| Q-20 | AS 更新与压缩策略 | `Build`/`Update` 显式模式，`allowUpdate`/`allowCompaction` 创建时冻结；scratch 由 RHI 内部池管理 | v0.7（5.16、4.18） |
| Q-21 | SBT 由谁计算布局 | RHI 计算区域偏移/步长并对齐，渲染器只写组索引与局部数据 | v0.7（5.17、4.19） |
| Q-22 | 网格着色是否新增管线对象 | 不新增；复用 `Pipeline` 的 `Mesh/Task` 阶段与 `PipelineType::Mesh` | v0.7（5.8、5.18） |
| Q-23 | AS 压缩目标如何确定大小 | 新增 `GetAccelerationStructureCompactedSize` 与 `AccelerationStructureDesc.explicitSize`；Compact 目标 `allowCompaction=false` | v0.8（5.2、5.16、4.18） |
| Q-24 | 无对应阶段的能力位如何处理 | 移除 `geometryShader`/`tessellation`；几何/曲面细分显式列为非目标 | v0.8（1.2、5.1） |
| Q-25 | `SubmissionToken` 是否持有 Fence 指针 | 改为值语义 `deviceId + queueId + value`；`Submit` 不再接受外部 `Fence*`；完成性经 `Device::IsTokenComplete`、等待经 `Device::WaitForToken` | v0.9（5.4、C-46） |
| Q-26 | 录制与提交的职责边界 | `End` 只产出 IR；`Submit` 负责状态解析、屏障插入与 finalize；录制期数据必须由 IR 拷贝 | v0.9（4.2、4.3、C-47） |
| Q-27 | Caps 的 0 值语义混乱 | `0` 表示不支持/未填充，`kUnlimited` 表示无限制；能力位默认 false；CreateDevice 校验完整性 | v0.9（5.1、C-45） |
| Q-28 | 光追签名缺口（组缺少 shader、layout 类型不一致、Compact 无源） | 增加 `ShaderGroupDesc.shader`；改用 `Handle<PipelineLayout>`；增加 `compactSource` | v0.9（5.16、5.18、C-49） |
| Q-29 | Bindless ABI 与多堆 | 固定 4 数组顺序、按类型独立索引；`SetBindlessHeap(setSlot,binding,heap)`；`Free` 接受多队列 token | v0.9（5.3、5.14、C-50） |
| Q-30 | 瞬态池如何把 pass 序号映射到命令位置 | 增加 `BeginPass/EndPass` 显式推进；`[firstUse,lastUse]` 必须落在已声明 pass 内 | v0.9（已由 Q-35 修订） |
| Q-31 | SBT 每帧局部数据的更新路径 | 增加 `allowLocalDataUpdate` 与 `UpdateLocalData`，避免整表重建 | v0.9（5.17、4.19、C-41） |
| Q-32 | 格式块信息与最优对齐的误用 | 增加 `FormatInfo`/`GetFormatInfo`；`optimal*Alignment` 仅性能建议，不参与硬校验 | v0.9（5.1、5.2、C-51） |
| Q-33 | SwapChain 归属与呈现模式 | 由各后端经 `Device::CreateSwapChain` 创建并交由 Device 拥有（平台层仅提供 `nativeSurface`）；统一 `OutOfDate`；以 `PresentMode` 取代 `SetVSync(bool)` | v0.9 / v1.1（5.2、5.9、C-52） |
| Q-34 | Metal 是否作为必测后端 | 定位为可选后端：按 Caps 抽测；光追与网格着色均不实现（`Caps.rayTracing=false`、`Caps.meshShader=false`）；不作为 M9 退出条件 | v0.9（7.4） |
| Q-35 | 瞬态池如何支持跨 pass 寿命 | 新增 `DeclarePasses(passCount)` 声明整帧 pass 范围；`BeginPass/EndPass` 仅作括号校验 | v0.9-r2（5.15、4.17、C-36） |
| Q-36 | 只读深度附件如何声明 | 新增 `RenderPassAttachment.readOnly`；Pass 内按 `DepthRead`，要求 `depthWrite=false` | v0.9-r2（5.3、5.10、C-53） |
| Q-37 | 深度/模板上传与拷贝如何选平面 | 上传/拷贝/解析统一增加 `TextureAspect aspect` | v0.9-r2（5.5、5.10、C-54） |
| Q-38 | 缓冲回读缺少 staging 信息 | `ReadbackTicket` 增加 `stagingBuffer`/`bufferOffset`；缓冲回读由调用者填写 | v0.9-r3（5.6） |
| Q-39 | `CreateFence`/`Handle<Fence>` 在移除外部 `Fence*` 后无信号入口 | 移除 `CreateFence`/`GetFence`/`Destroy(Handle<Fence>)`，`Fence` 仅作为队列内部只读时间线 | v0.9-r4（5.2、5.4、C-46） |
| Q-40 | 带跨距/压缩纹理回读无法仅凭 `size`/`extent` 去跨距 | `ReadbackTicket` 补充 `stagingSize`/`tightRowBytes`/`rowCount`，按实际跨距尺寸读取与校验 | v0.9-r4（5.6） |
| Q-41 | AS 引用校验与同队列屏障/跨队列 `waitTokens` 流水线冲突 | 区分 GPU 流水线引用（同队列顺序/屏障或 `waitTokens`）与 CPU 完成性（压缩尺寸/回收） | v0.9-r4（5.7、5.16、4.18） |
| Q-42 | `RasterizerState` 同时存在 `depthClip` 与 `depthClampEnable` | 统一为 `depthClampEnable` 单字段，消除非法组合歧义 | v0.9-r4（5.10、附录 A） |
| Q-43 | 自动屏障模式下 SwapChain 图像如何触发 `RenderTarget → Present` | `CommandList` 新增 `PrepareForPresent`，在 `End()` 前显式声明呈现转换 | v0.9-r5（5.3、5.9、4.4、4.11） |
| Q-44 | `QueryResult` 无法承载多项 `PipelineStatistics` 计数器 | `QueryResult` 增加 `PipelineStatisticsData pipelineStats` 子结构 | v0.9-r5（5.12） |
| Q-45 | `QueryPool` 飞行中销毁与延迟销毁冲突 | 仅 `ResetQueryPool` 禁止飞行中调用；`Destroy` 统一走 4.1 延迟回收且不依赖“结果已读取” | v0.9-r5（5.3、5.12、4.9、C-26） |
| Q-46 | `ShaderResourceBinding` 缺少 `set` 槽位号 | 增补 `set` 字段以支持多 set 反射与管线布局校验 | v0.9-r6（5.8） |
| Q-47 | `TextureType` 无法表达数组视图类型 | 新增 `TextureViewType`（含 `Texture1DArray`/`Texture2DArray`/`CubeArray`）用于 `TextureViewDesc` | v0.9-r6（5.1、5.10） |
| Q-48 | 用户创建的 `MemoryType::Upload` 缓冲缺少 CPU 写入入口 | 开放 `Device::MapBuffer`/`UnmapBuffer`（仅限 `Upload` 缓冲），由调用者按帧槽/token 隔离在飞区间 | v0.9-r6（5.2、4.10） |
| Q-49 | `GetAccelerationStructureBuildSizes` 接收 `BuildDesc` 并忽略 `dst`/`flags` 无法准确算尺寸 | 改为接收 `AccelerationStructureDesc` 与 `AccelerationStructureBuildFlags`，不再忽略 `flags` | v0.9-r7（5.2、5.16） |
| Q-50 | 组合深度/模板格式按 `aspect` 上传或回读时单一 `bytesPerBlock` 无法推导平面尺寸 | `GetFormatInfo` 增补默认参数 `TextureAspect aspect = TextureAspect::All` | v0.9-r9（5.2、5.5、5.6、C-54） |
| Q-51 | `BindlessTable` 与普通绑定混放同一 `BindingLayout` 时与 `BindingSet` 一一对应校验冲突 | 规定 `BindlessTable` 独占专用 `BindingLayout`，仅经 `SetBindlessHeap` 绑定，禁止创建 `BindingSet` | v0.9-r9（5.7） |
| Q-52 | `UploadTextureDesc::depthPitch` 与 3D 纹理 Z 切片步长 `slicePitch` 语义混淆 | 更名为 `arrayLayerPitch` 专用于数组纹理；明确 `Extent3D` 中 `width==0 && height==0` 表示整层（含完整深度） | v0.9-r9（5.5） |
| Q-53 | 4.20 要求手动模式下调用者负责 AS 屏障，但 `BarrierDesc` 缺失 AS 句柄 | `BarrierDesc` 增补 `Handle<AccelerationStructure>`，三选一并限制 AS 合法状态集 | v0.9-r10（5.10、4.20） |
| Q-54 | PushConstant、间接参数、纹理维度/视图兼容与 `BufferViewDesc` 缺少后端硬性校验 | 补齐 PushConstant 4 字节对齐、间接参数二进制布局/stride、纹理维度与视图兼容矩阵、`BufferViewDesc` 越界/对齐校验及 RenderPass 内禁止 `ResetQueryPool`/纹理拷贝 | v0.9-r10（5.3、5.8、5.10） |
| Q-55 | 瞬态资源衍生的 `TextureView`/`BufferView` 在 `EndFrame` 后生命周期未定义 | 规定衍生视图随源瞬态资源在 `EndFrame` 时自动失效并按帧水位一并回收，避免每帧视图泄漏 | v0.9-r11（5.15、4.17） |
| Q-56 | 队列命令权限、管线/Pass 格式匹配、拷贝合法性与查询类型错配存在边界缺口 | 补齐三类队列命令权限矩阵、`SetPipeline`/`CreatePipeline` 附件格式校验、拷贝重叠/采样数/块对齐规则、AS 禁用 `queueOwnershipTransfer` 及查询类型错配校验 | v0.9-r11（5.3、5.8、5.10、5.12） |
| Q-57 | 录制期底层参数对齐与 RenderPass 内外调用边界仍有细节缺口 | 明确 `Draw*`/`DispatchMesh*` 须在 RenderPass 内、`Dispatch*`/`DispatchRays*` 须在 RenderPass 外，禁止空 RenderPass，补齐顶点/索引/光追几何与实例缓冲对齐校验及 `ClearBuffer` `size==0` 语义 | v0.9-r12（5.3、5.16） |
| Q-58 | `Caps.wireframe` 混控 `Line`/`Point` 导致 D3D12/Metal 无法准确表达；`rayQuery` 缺少对 `rayTracing` 的依赖校验 | 新增 `Caps.pointFillMode` 独立门控 `PolygonMode::Point`，`wireframe` 专指 `Line`；`rayQuery=true` 纳入 `rayTracing=true` 依赖校验 | v0.9-r13（5.0、5.1、5.10、C-45、附录 A） |
| Q-59 | 超出 `Caps` 硬件上限时部分接口返回 `InvalidArgument`、部分返回 `Unsupported`，缺乏统一标准 | 统一规定：超出 `Caps` 硬件上限一律返回 `Unsupported`，参数自身非法（0 值、越界、未对齐）返回 `InvalidArgument` | v0.9-r13（5.0、5.3、5.7、5.8、5.10、附录 B） |
| Q-60 | `ReadbackDesc.rowPitch == 0` 与契约 8 要求 `desc.rowPitch == ticket.rowPitch` 在 D3D12（256B 对齐）下冲突 | 明确 `desc.rowPitch == 0` 时由 `Enqueue` 按后端对齐要求自动计算实际 `ticket.rowPitch`，契约 8 仅在 `desc.rowPitch != 0` 时要求两者相等 | v0.9-r13（5.6） |
| Q-61 | `MemoryType::Upload` 禁用 `BufferUsage::Storage` 会阻断 Upload 缓冲作为 `ReadOnlyStorageBuffer`（SRV）的高性能读取路径 | 明确 `Upload` 缓冲仅禁止 `CopyDst` 与 GPU 写路径，允许声明 `Storage` 并绑定为 `ReadOnlyStorageBuffer`（禁止绑定为可写 `StorageBuffer`） | v0.9-r14（5.7、5.10） |
| Q-62 | 同一 `CommandList` 混用 Graphics/Compute/RayTracing 时绑定集与 PushConstant 作用域不明确 | 明确按三个独立绑定点（Graphics+Mesh / Compute / RayTracing）维护状态；切换不兼容 `PipelineLayout` 后受影响槽位与 PushConstant 失效 | v0.9-r14（5.3） |
| Q-63 | `VertexBinding::instanceStepRate != 1` 与 `RasterizerState::lineWidth != 1.0f` 缺少 Caps 预查入口 | `Caps` 增补 `vertexAttributeDivisor` 与 `wideLines`，不支持时 `CreatePipeline` 返回 `Unsupported` | v0.9-r14（5.1、5.8、5.10、附录 A） |
| Q-64 | 连续多个不同分辨率的 RenderPass 之间视口/裁剪是否重置未定义，导致 Metal 与 Vulkan/D3D12 行为分裂 | 规定每次 `BeginRenderPass` 自动将视口与裁剪重置为当前 `renderArea`（为零时取附件全尺寸），`stencilReference`/`blendConstants` 仅在 `Reset` 后复位 | v0.9-r15（5.3） |
| Q-65 | `Destroy(Compiling Pipeline)` 取消不阻塞，但依赖的 `Shader`/`Layout` 在编译期禁删导致销毁竞态 | 明确取消后对外逻辑引用立即解除，调用者可安全 `Destroy` 依赖对象，底层由内部引用计数延续至后台编译线程退出后释放 | v0.9-r15（4.13） |
| Q-66 | `BindlessHeap::WriteBuffer` 允许 `BufferUsage::Uniform` 与存储缓冲数组 ABI/对齐校验冲突，且 `ClearBuffer` 未排除 `Readback` 缓冲 | 收紧 `WriteBuffer` 仅允许 `BufferUsage::Storage`；明确 `ClearBuffer` 仅允许 `MemoryType::GpuOnly` 缓冲 | v0.9-r17（5.3、5.14） |
| Q-67 | 组合深度/模板格式（`D24UnormS8Uint`/`D32FloatS8Uint`）用 `TextureAspect::All` 做采样或缓冲↔纹理拷贝在 Vulkan/D3D12/Metal 均不可实施 | 规定组合深度/模板格式的渲染附件须使用 `All`，而采样视图、上传、回读及缓冲↔纹理拷贝禁止使用 `All`（须按 `DepthOnly`/`StencilOnly` 分次操作），单平面深度格式的 `All` 等价于 `DepthOnly` | v0.9-r18（5.5、5.6、5.10） |
| Q-68 | 附录 A 将 Vulkan Pass 外清屏映射为 `vkCmdClearColorImage`/`vkCmdClearDepthStencilImage`，与 5.3 要求的 `RenderTarget`/`DepthWrite` 状态及用途冲突 | 修正附录 A，明确 Vulkan 后端与 Metal 一致，采用空 Dynamic Rendering / RenderPass（`LOAD_OP_CLEAR` + `STORE_OP_STORE`）实现 Pass 外清屏 | v0.9-r20（附录 A） |
| Q-69 | Vulkan/D3D12 加速结构增量 `Update` 要求各几何图元数与 TLAS 实例数不可变，且跨队列引用须覆盖在飞 `Update` 水位 | 补齐 `Update` 的图元数与 TLAS `instanceCount` 不可变约束，并将 4.18 水位追踪推广至全部写操作（`Build`/`Update`/`Clone`/`Compact`） | v0.9-r20（5.16、4.18、C-40） |
| Q-70 | Vulkan `vkCmdResolveImage` 不支持深度/模板，且三大后端深度/模板解析默认模式不统一 | 修正附录 A 深度/模板解析映射（Vulkan 走 `VK_KHR_depth_stencil_resolve` 或着色器、D3D12 走 `ResolveSubresourceRegion`），并规定颜色默认 Average、深度/模板统一 `SampleZero` | v0.9-r21（5.10、附录 A） |
| Q-71 | 默认 `TextureViewDesc` 的 `mipCount=0` 展开为多级 mip，直接绑定为渲染附件或清屏目标在三大后端均非法 | 规定所有渲染附件、`resolveView` 与 `ClearRenderTarget`/`ClearDepthStencil` 视图解析后须满足 `mipCount == 1`，且 `ClearDepthStencil` 须满足 `aspect == All` | v0.9-r21（5.3、5.10） |
| Q-72 | `TextureDesc::initialState` 允许传入任意状态，但 Vulkan `vkCreateImage` 仅支持 `UNDEFINED`/`PREINITIALIZED` | 新建资源的 `TextureDesc`/`BufferDesc::initialState` 收敛为仅允许 `Undefined`/`Common`（`Create*` 不隐式提交命令），外部状态声明仅限 `NativeTextureImportDesc` | v0.9-r21（5.10、4.2） |
| Q-73 | D3D12 `ResolveSubresourceRegion` 原生不支持 `SampleZero`（仅支持 `MIN`/`MAX`/`AVERAGE` 等），与 5.10 深度/模板默认 `SampleZero` 约定冲突 | 保持深度/模板默认 `SampleZero` 语义不变，修正附录 A 明确 D3D12 深度/模板解析须通过着色器（`Texture2DMS::Load(..., 0)`）模拟 | v0.9-r24（附录 A） |
| Q-74 | 4.2 自动屏障提交期分支仅覆盖存储/UAV 写后写，遗漏 `CopyDst`/`ResolveDst` 连续写与 Pass 外清屏后紧跟 RenderPass 的同状态写后写/写后读 | 扩展 4.2/C-48/T-33，将除 RenderPass 内固定功能附件连续写之外的全部同状态写后写/跨 Pass 写-读纳入自动与手动屏障规则 | v0.9-r24（4.2、C-48、T-33） |
| Q-75 | `BindlessIndex` 缺少所属堆标识，导致 C-50/T-35“跨堆索引必须拒绝”无法实施 | 为 `BindlessIndex` 增加仅 CPU 侧校验的 `heapId`（不进入着色器 ABI），在 `Write*`/`Free` 校验跨堆返回 `ValidationFailed` | v0.9-r25（5.14、4.16） |
| Q-76 | `CopyTexture` 的“同块字节数兼容族”违反 D3D12 跨 Typeless 家族拷贝限制且与压缩/非压缩块尺寸冲突 | 收紧 `CopyTexture` 颜色格式兼容为完全相同格式或仅 sRGB 编码差异的同布局格式，跨格式位重解释走缓冲中转或视图重解释 | v0.9-r25（5.3） |
| Q-77 | `GetFormatInfo` 对“未支持格式返回 0”与 `RGB32*` 顶点属性校验冲突 | 明确 `GetFormatInfo` 返回格式静态物理布局信息，与当前 GPU 纹理格式支持度 `QueryFormatSupport` 解耦 | v0.9-r25（5.2） |
| Q-78 | 手动模式下 `AcquireNextImage` 后 SwapChain 图像初始状态及默认 `TextureUsage` 未定义 | 约定手动模式下获取后统一逻辑初始状态为 `Undefined`（由后端吸收原生布局差异），默认仅保证 `ColorAttachment | Present` | v0.9-r25（5.9） |
| Q-79 | 自动屏障模式下无法静态推断 `BindlessHeap` 动态索引访问的资源子集，存在全堆插屏障或漏屏障风险 | 规定 `BindlessHeap` 间接引用资源不参与自动屏障推断，自动模式下亦由调用者显式 `ResourceBarrier` 转换并同步更新全局状态表 | v0.9-r26（5.14、4.2、4.16） |
| Q-80 | 4.20 要求自动屏障在 TLAS 构建前对“被引用的 BLAS”做逐资源转换，但提交期无法读取 `GpuOnly` `instanceBuffer` | 改为在当前队列存在未同步 `AccelerationStructureWrite` 时发射全局/管线级 AS 内存屏障，统一推进挂起的 BLAS 写状态 | v0.9-r26（4.20） |
| Q-81 | `BufferViewDesc` 纹素视图仅排除压缩格式，未排除深度/模板与 sRGB 格式，组合深度/模板导致 `bytesPerBlock == 0` 除零 | 收紧纹素视图格式为 `!compressed && !depth && !stencil && !srgb && bytesPerBlock > 0` | v0.9-r26（5.10） |
| Q-82 | D3D12 `CopyTextureRegion` 对偏移（512B）与行跨距（256B）是硬件/API 硬性要求，与 `optimalBufferCopy*Alignment` 仅作性能建议冲突且在 Copy 队列无法模拟 | `Caps` 增补硬性下限 `minBufferCopyOffsetAlignment`/`minBufferCopyRowPitchAlignment` 约束直接 GPU 缓冲↔纹理拷贝与回读，`UploadTexture` 保持 CPU 侧按块对齐 | v0.9-r27（5.0、5.1、5.3、5.5、5.6、C-51） |
| Q-83 | `DispatchRays` 校验 `index < recordCount` 对记录数为 0 的 SBT 区域（如无 Callable）造成数学越界死锁 | 规定记录数为 0 的 `Miss`/`Hit`/`Callable` 区域对应起始索引必须为 0（非 0 返回 `InvalidArgument`），仅非空区域校验 `index < recordCount` | v0.9-r27（5.3、5.18、4.19） |
| Q-84 | 手动屏障模式下瞬态池插入 `Undefined → target` 状态转换与 5.3/4.2“手动模式不得偷偷插入自动屏障”及显式 `ResourceBarrier` 冲突 | 区分纯别名内存屏障与状态转换屏障：手动模式下池仅在物理复用时插入纯别名内存屏障，状态转换完全由调用者显式 `ResourceBarrier` 负责 | v0.9-r27（5.15、4.17） |
| Q-85 | D3D12 `ClearBuffer` 使用 UAV 清零与 5.3 仅要求 `CopyDst` 及手动模式 `CopyDst` 状态冲突 | D3D12 仅在缓冲声明 `Storage` 且处于自动模式时可使用 UAV/Compute 清零；其余情况与 Copy 队列统一采用暂存缓冲分块 `CopyBufferRegion` | v0.9-r29（5.3、附录 A） |
| Q-86 | 5.16 TLAS 实例结构缺少 `flags` 位定义，且 `GpuOnly` 实例缓冲无法由 D3D12 CPU 侧转换 | 显式定义 `AccelerationStructureInstanceFlags`（与 Vulkan/D3D12 位定义二进制一致），声明 64 字节布局与两大后端二进制兼容、无需转换 | v0.9-r29（5.16） |
| Q-87 | `BindlessHeap` 在 `bindlessUpdateAfterBind=false` 下以“本帧”划界在 N 帧并行时仍与前序在飞提交冲突 | 将禁止 `Write*` 的窗口精确为“存在任意未完成的在飞提交引用该堆”，多帧并行按帧槽分堆或由后端多缓冲 | v0.9-r29（5.14、4.16、C-34） |
| Q-88 | `BeginRenderPass(readOnly=false)` 未明确深度附件入口取 `DepthWrite` 还是 `DepthReadWrite` | 规定 `readOnly=false` 的深度/模板附件在 Pass 入口统一按 `DepthReadWrite` 处理，手动模式下 `DepthWrite` 与 `DepthReadWrite` 入口等价兼容 | v0.9-r29（5.3、4.2） |
| Q-89 | `AccelerationStructure::IsBuilt()` 等价于 `IsBuildCompleteOnCpu` 导致在飞 `Update` 期间退回 `false` | 将 `IsBuilt()` 语义固定为首次构建完成（单调置 `true`），CPU 侧压缩查询与回收继续以 `IsBuildCompleteOnCpu` 为准 | v0.9-r29（5.16、4.18） |
| Q-90 | 5.9 `AcquireResult::imageReady` 注释限用于 `waitTokens` 与正文“与普通 token 一视同仁”冲突，且与 Vulkan 二元信号量不可 CPU 等待/单次消费冲突 | 统一为一次性提交等待凭据：仅允许在首次 `Submit` 的 `waitTokens` 消费一次，禁止传 `WaitForToken`/`IsTokenComplete` 及重复消费 | v0.9-r30（5.9、C-32） |
| Q-91 | 深度/模板显式 `ResolveTexture` 仅要求 `CopySrc`/`CopyDst` 在 Vulkan/D3D12 无法创建附件/SRV 视图，且 `resolveView` 遗漏附件用途校验 | 深度/模板 `ResolveTexture` 要求 `src` 额外声明 `Sampled | DepthStencil`、`dst` 额外声明 `DepthStencil`（并禁止 `dst` 为 1D/3D）；补齐 `resolveView` 用途校验 | v0.9-r30（5.10、附录 A） |
| Q-92 | `WaitPipelineReady` 缺失 `Failed`/`Ready`/无效句柄返回码，且 `WaitPipelineReady`/`GetQueryResults` 传 `UINT64_MAX` 处理未统一 | `WaitPipelineReady` 对 `Failed` 返回 `ShaderCompileFailed`、`Ready` 返回 `Ok`；两接口传入 `UINT64_MAX` 统一返回 `InvalidArgument` | v0.9-r30（1.3、5.2） |
| Q-93 | `PrepareForPresent` 缺失参数合法性校验与手动模式语义说明 | 补齐 `swapChain`/`imageIndex`/已获取状态校验，明确手动模式下不插入隐式屏障、仅作 Debug 断言标记 | v0.9-r30（5.3） |
| Q-94 | `CopyBufferToTexture`/`CopyTextureToBuffer` 漏检 `slicePitch` 与缓冲越界，且 D3D12 无原生独立 `slicePitch` | 规定非 0 `slicePitch` 须 `>= rowPitch * 块行数` 且为 `rowPitch` 整数倍、总跨距不越界，D3D12 非紧密 Z 切片由后端逐层拆分 `CopyTextureRegion` | v0.9-r31（5.3） |
| Q-95 | 4.18 `AccelerationStructureRuntime` 缺少首次构建水位字段，无回调下无法惰性判定 `IsInitialBuildComplete` | 增补 `initialBuildQueue`/`initialBuildValue`（后续 `Update` 不覆写），按队列 `GetCompletedValue()` 惰性判定 | v0.9-r31（4.18） |
| Q-96 | `PipelineDesc` 在无深度附件或纯深度格式下开启深度/模板测试与写入的合法性未定义 | 规定 `depthFormat == Undefined` 时禁止开启深度/模板测试与写入，无模板格式禁止开启 `stencilEnable`，违反返回 `InvalidArgument` | v0.9-r31（5.8） |
| Q-97 | 5.7 规定“同一绑定集内 `binding` 不得重复”与 `arrayCount > 1` 通过多条 `BindingItem(binding, arrayElement)` 绑定数组自相矛盾 | 改为 `BindingLayoutDesc.items` 内 `binding` 不得重复、`BindingSetDesc.items` 内 `(binding, arrayElement)` 组合不得重复，全部数组元素须完整提供 | v0.9-r33（5.7） |
| Q-98 | SwapChain `imageReady` 凭据（`IsTokenComplete` 恒为 `false`）若被 `BindlessHeap::Free` 等接受会导致槽位永久泄漏 | 区分队列提交 token 与 `imageReady` 凭据，在 `Free`/`Register`/`UpdateLocalData`/`Present`/`WaitForToken` 中统一拒绝 `imageReady`（返回 `InvalidArgument`） | v0.9-r33（5.2、5.6、5.9、5.14、5.17、4.16、C-32） |
| Q-99 | 5.3 `BeginRenderPass` 在 `renderArea` 为零时“取首个附件全尺寸”与“落在所有附件交集内”冲突 | 规定仅 `x==0 && y==0 && width==0 && height==0` 时自动取全部有效附件的交集尺寸（最小宽高），其余含 0 组合返回 `InvalidArgument` | v0.9-r33（5.3） |
| Q-100 | 5.14 契约 2/3 与 4.16 的 `BindlessIndex` 跨堆/越界校验顺序不一致，且 `WriteBuffer` 漏检解析后 `size > 0` | 统一以 `slot == 0` → `heapId` → 越界 → `state/generation` 顺序校验，并要求 `WriteBuffer` 解析后 `size > 0`（`offset < buffer.size`） | v0.9-r33（5.14、4.16） |
| Q-101 | 只读深度/模板附件（`readOnly=true`）允许 `LoadOp::DontCare`/`StoreOp::DontCare` 在 Vulkan 下存在写访问语义冲突 | 规定 `readOnly=true` 时 `loadOp` 必须为 `Load`、`storeOp` 必须为 `Store`（Vulkan 后端映射为 `STORE_OP_NONE`），禁止 `Clear`/`DontCare` | v0.9-r33（5.3、5.10、C-53、T-38） |
| Q-102 | `CreateTexture` 未禁 `Present`、RenderPass 禁“全局屏障”表述与 API 不符、`allowedViewFormats`/视图 `Storage` 校验与 `CopyTexture` 块对齐缺失、同 `setSlot` 多 `BindlessTable` 在 Vulkan 难以映射 | 补齐 `CreateTexture` 禁 `Present`、RenderPass 禁 `ResourceBarrier`/`ResourceBarriers`、`allowedViewFormats` 兼容性与视图格式 `FormatSupport` 校验、`CopyTexture` 压缩块对齐，并收紧每专用 `BindingLayout` 单 `BindlessTable` | v0.9-r33（5.3、5.7、5.10、5.14、4.5、C-50） |
| Q-103 | `CopyBufferToTexture`/`CopyTextureToBuffer`/`UploadTexture`/`ReadbackManager::Enqueue` 未禁止多采样纹理（`sampleCount > 1`），且 `CreateTexture` 在 `sampleCount > 1` 时未禁止压缩格式 | 明确上述缓冲↔纹理传输均要求 `sampleCount == 1`（多采样纹理须先 `ResolveTexture`），`CreateTexture` 在 `sampleCount > 1` 时禁止压缩格式（违反返回 `InvalidArgument`） | v0.9-r34（5.3、5.5、5.6、5.10） |
| Q-104 | `BarrierDesc` 未限制 `QueueType::Copy`/`Compute` 队列上的合法 `ResourceState` 范围，与 D3D12/Vulkan 队列阶段/状态约束冲突 | 明确 `Copy` 队列仅允许 `Undefined`/`Common`/`CopySrc`/`CopyDst`，`Compute` 队列禁止图形专属状态（`RenderTarget`/`Depth*`/`Resolve*`/`Present`/`VertexBuffer`/`IndexBuffer`），违反返回 `Unsupported` | v0.9-r34（5.10） |
| Q-105 | `UploadManager::Flush` 契约 2 无条件声明“完成必要布局/状态转换”，与 5.3/4.2 手动模式禁止隐藏屏障冲突 | 明确自动模式下由提交期屏障解析器插入状态转换；手动模式下 `Flush` 仅录制 Copy 命令，由调用者显式 `ResourceBarrier` 负责 `CopyDst` 入口与后续转换 | v0.9-r34（5.5） |
| Q-106 | `ReadbackManager::Enqueue` 漏检源纹理 `CopySrc`、`mip`/`arrayLayer` 越界、`Recording` 且 RenderPass 外调用及 `out != nullptr` | 补齐 `Enqueue` 全部前置校验与手动模式状态约定，并与 `UploadManager::Flush` 保持一致 | v0.9-r34（5.6） |
| Q-107 | `VertexBinding::instanceStepRate == 0` 在 Metal 合法性失败、Vulkan 需独立扩展特性 | 规定 `perInstance == true` 时 `instanceStepRate >= 1`（为 0 返回 `InvalidArgument`）；同步 7.1/T-35 Bindless `setSlot` 措辞与 5.3 `Compute` 队列 `SetBindlessHeap` 说明 | v0.9-r34（5.3、5.8、5.10、7.1、T-35） |
| Q-108 | `BindlessHeap` 保留 `slot=0`（数组长度为 `容量+1`）与 `Caps.maxBindless*` 上限校验存在 `+1`/`+4` 溢出冲突 | 规定 `Caps.maxBindless*` 与 `Caps.maxBindlessDescriptors` 报告扣除保留 `slot=0` 后的最大可用容量，后端填充 Caps 时预留保留槽位；四项求和按 64 位防溢出 | v0.9-r35（5.1、5.14、C-45） |
| Q-109 | `Caps.maxBindingsPerSet`/`maxColorAttachments` 默认 `kUnlimited` 导致 `CreateDevice` 完整性校验失效，且遗漏部分下限校验 | 两字段默认值改为 `0`；5.0/C-45 补齐 `maxSamplerAnisotropy >= 1`、`maxDrawIndirectCount >= 1` 及 `bindless=true` 时 `maxBindingsPerSet >= 4` 校验 | v0.9-r35（5.0、5.1、C-45） |
| Q-110 | 4.1 要点 6 称 `SwapChain::Resize` 旧图像走延迟回收，与 5.9 及 D3D12 `ResizeBuffers` 强制同步释放冲突 | 统一 4.1 要点 6 与 5.9：`Resize` 内部先同步等待在飞呈现完成，再立即释放旧原生图像并失效旧句柄 | v0.9-r35（4.1） |
| Q-111 | `Texture3D` 仅允许 `Texture3D` 视图但未禁止 `ColorAttachment`，与 Vulkan 禁止 3D 视图作为渲染附件冲突 | 在 5.10 明确 `Texture3D` 禁止声明 `ColorAttachment`/`DepthStencil`（3D 写入统一走 `Storage`） | v0.9-r35（5.10） |
| Q-112 | `ShaderStageFlags::AllGraphics`（含 `Task|Mesh`）与 `None`（全阶段）在特性关闭时未明确后端过滤语义 | 明确 `None`/`AllGraphics` 在 `CreateBindingLayout` 内按当前 `Caps` 自动过滤未启用阶段位；显式单独指定未启用阶段返回 `Unsupported` | v0.9-r35（5.7） |
| Q-113 | `WriteTimestamp` 允许“后端允许的时间戳点”缺少对应 `Caps` 查询位，导致 RenderPass 内采样跨后端分裂 | 统一收紧 `WriteTimestamp` 仅允许在 RenderPass 外调用（RenderPass 内返回 `ValidationFailed`） | v0.9-r35（5.3、5.12） |
| Q-114 | 4.18 `CanReferenceOnGpu` 缺少同提交预分配水位更新说明，且文首摘要、5.7 与附录 A 存在同步残留/表述偏差 | 补充 4.18 同提交预更新水位说明；更新文首摘要至 r35；清理 5.7 冗余表述；修正附录 A D3D12 存储缓冲范围与加速结构列 | v0.9-r35（文首、5.7、4.18、附录 A） |
| Q-115 | `UploadBufferDesc::size == 0` 注释写“从 offset 到 buffer 末尾”与 5.5 契约 15“取 `data.size()`”冲突 | 修正 `UploadBufferDesc::size` 注释为“0 表示取 `data.size()`”，与契约 15 统一 | v0.9-r36（5.5） |
| Q-116 | `CopyAccelerationStructure(Clone)` 未约束 `dst` 的 `allowUpdate`/`allowCompaction` 不得超出 `src`，且 5.16 契约 5 漏同步 `initialBuild*` | 规定 `Clone` 目标不得开启 `src` 未开启的 `allowUpdate`/`allowCompaction`，并补齐首次构建水位字段说明 | v0.9-r36（5.16） |
| Q-117 | 3D 纹理非紧密 `slicePitch` 仅要求为 `rowPitch` 整数倍，在 D3D12 按 Z 切片拆分 `CopyTextureRegion` 时违反 512 字节偏移对齐 | 要求非紧密 Z 切片的 `slicePitch` 同时满足 `Caps.minBufferCopyOffsetAlignment` 倍数 | v0.9-r36（5.3） |
| Q-118 | `UniformBuffer` 绑定未覆盖 D3D12 CBV `SizeInBytes` 256 字节硬对齐，大缓冲尾部小尺寸绑定会越界 | 规定 `BufferUsage::Uniform` 底层物理分配尺寸向上对齐至 `Caps.minUniformBufferOffsetAlignment`，D3D12 创建 CBV 时将 `SizeInBytes` 向上对齐 | v0.9-r36（5.7、5.10） |
| Q-119 | `VertexBinding::stride == 0` 违反 Metal `MTLVertexBufferLayoutDescriptor::stride` 必须 `> 0` 的约束 | 收紧 `VertexBinding::stride > 0`（为 0 返回 `InvalidArgument`） | v0.9-r36（5.8、5.10） |
| Q-120 | Vulkan 规范禁止在纯 Transfer 队列族录制 `vkCmdResetQueryPool`，与 5.3 Copy 队列 `ResetQueryPool` 存在实现歧义 | 在附录 A 明确 Vulkan 纯 Transfer 队列开启 `Caps.timestampAtBlit` 时须依赖 `hostQueryReset`（`vkResetQueryPool`），否则置 `false` | v0.9-r36（附录 A） |
| Q-121 | `CopyBuffer` 与同子资源 `CopyTexture` 允许不重叠自拷贝，与 D3D12 `COPY_SOURCE`/`COPY_DEST` 状态互斥冲突 | 禁止 `CopyBuffer` 的 `src == dst`，并禁止 `CopyTexture` 的同 `mip`/`arrayLayer` 自拷贝（跨 mip/layer 允许） | v0.9-r37（5.3） |
| Q-122 | 组合深度/模板单平面纹理拷贝与 Vulkan `vkCmdCopyImage` 冲突；深度/模板与 MSAA 纹理局部拷贝与 D3D12 `CopyTextureRegion` 冲突 | 规定 `CopyTexture` 对组合深度/模板格式仅允许 `aspect == All`，深度/模板及 MSAA 纹理仅允许整子资源拷贝 | v0.9-r37（5.3、5.10） |
| Q-123 | 附录 A 将 D3D12 颜色解析映射为 `ResolveSubresource`，无法支持 `ResolveTextureDesc` 局部偏移与子区域 | 修正附录 A D3D12 颜色解析映射为 `ResolveSubresourceRegion`（`D3D12_RESOLVE_MODE_AVERAGE`） | v0.9-r37（附录 A） |
| Q-124 | 4.2 自动屏障状态表仅按 `(资源槽位, 队列)` 描述，无法支持 Mipmap 生成与跨 mip 拷贝的子资源并行状态 | 将 4.2 `UsageEvent` 与全局状态表对纹理细化至子资源 `(mip, arrayLayer)` 粒度（一致时折叠为整资源快路径） | v0.9-r37（4.2） |
| Q-125 | 5.10 `CreateTexture` 遗漏压缩纹理禁 `Texture1D` 与 mip 0 块对齐校验，与附录 D 规则 5 及 D3D12 脱节 | 在 5.10 补齐压缩格式禁 `Texture1D` 及 mip 0 宽高须为 `blockExtent` 整数倍校验 | v0.9-r37（5.10） |
| Q-126 | 5.15 `TransientResourcePool` 未禁止 `SharingMode::Concurrent`，跨队列资源无法保证帧内别名安全 | 在 5.15 契约 3 明确瞬态资源仅允许 `SharingMode::Exclusive` | v0.9-r37（5.15） |
| Q-127 | 4.13 第 1 条“共享同一底层句柄”与第 6 条独立 `Destroy` 取消不影响其他调用方冲突 | 明确相同描述的异步请求各分配独立 `Handle<Pipeline>`，共享同一底层编译条目与引用计数 | v0.9-r38（4.13） |
| Q-128 | 直接绑定 `ReadOnlyStorageBuffer`/`StorageBuffer` 及 `BindlessHeap::WriteBuffer` 未要求解析后 `size` 为 4 字节倍数，与 D3D12 Raw Buffer 视图对齐冲突 | 补齐两者解析后 `size` 须为 4 字节倍数的校验（否则 `InvalidArgument`） | v0.9-r38（5.7、5.14） |
| Q-129 | `SwapChain::Resize(0,0)` 最小化状态下 `GetExtent()` 与误调 `AcquireNextImage`/`Present` 行为未定义 | 明确最小化后 `GetExtent()` 返回 `{0,0}`，恢复前调用 `AcquireNextImage`/`Present` 返回 `SwapChainOutOfDate` | v0.9-r38（5.9） |
| Q-130 | 携带 `imageReady` 的 `Queue::Submit` 校验失败时消耗状态未明，且 5.12 漏同步 `pipelineStats` | 明确 `Submit` 失败回滚时不消耗 `imageReady`；5.12 同步补明未就绪禁用 `value`/`pipelineStats` | v0.9-r38（5.9、5.12） |
| Q-131 | `RenderPassAttachment::resolveView` 缺失入口状态定义，且 `ResolveDst` 无法在 Vulkan 下同时映射为 `TRANSFER_DST_OPTIMAL` 与附件布局 | 明确 `resolveView` 入口按 `RenderTarget`/`DepthWrite`/`DepthReadWrite` 处理，`ResolveSrc`/`ResolveDst` 专用于 Pass 外显式 `ResolveTexture` | v0.9-r39（5.3、4.2） |
| Q-132 | `DispatchRaysIndirect` 仅要求 `BufferUsage::Indirect` 的 `3×uint32` 缓冲在 D3D12 下无法直接传入 `ExecuteIndirect(DISPATCH_RAYS)`（需 104B 结构） | 要求 `args` 同时声明 `BufferUsage::Indirect | BufferUsage::Storage`，D3D12 后端通过前置 Compute 拼装并保存/恢复状态，补齐附录 A 映射 | v0.9-r39（5.3、5.18、附录 A） |
| Q-133 | `CreateAccelerationStructure`/`GetAccelerationStructureBuildSizes` 允许 `TriangleGeometryDesc` 缓冲句柄为空，但缺少索引 vs 非索引判定规则 | 明确创建/查询尺寸期统一以 `indexCount > 0` 判定索引几何，且 `Build` 期不得切换有/无索引模式或 `indexFormat` | v0.9-r39（5.16） |
| Q-134 | 附录 A 对 D3D12 模板 `SampleZero` 着色器模拟缺少硬件特性前提说明 | 补明 D3D12 模板写出依赖 `PSSpecifiedStencilRefSupported` 或按 bit 多 Pass 回退，不支持时 `Caps.depthResolve` 置 `false` | v0.9-r39（附录 A） |
| Q-135 | 4.17 伪代码滞后于 5.15 契约 3/8，且 5.14/4.16 的 Bindless 手动屏障遗漏 `StorageWrite` 与写后写说明 | 同步 4.17 伪代码校验与注释；5.14/4.16 补全 `StorageWrite` 及 Bindless 同状态写后写显式屏障要求 | v0.9-r39（5.14、4.16、4.17） |
| Q-136 | `Caps.maxMeshWorkgroupSize` 校验误置于 5.3 录制期而非 5.8 `CreatePipeline` | 将 `workgroupSize <= Caps.maxMeshWorkgroupSize` 校验归位至 5.8 `CreatePipeline`（超限返回 `Unsupported`） | v0.9-r39（5.3、5.8） |
| Q-137 | 5.10 纹理 1D/Cube 上限、5.3 附件 `arrayLayerCount` 一致性、`BarrierDesc` 资源/状态匹配及 5.7/5.10 `offset < buffer.size` 防下溢存在细节缺口 | 逐项补齐校验规则，闭合文档最后细节缺口 | v0.9-r39（5.3、5.7、5.10） |
| Q-138 | 5.10 `BufferViewDesc` 纹素视图仅校验静态物理布局，漏检当前设备硬件格式支持度（如 `RGB32*` 在 Metal/多数 Vulkan 硬件不可作为纹素缓冲） | 补齐纹素缓冲硬件格式支持度校验（可写 `StorageBuffer` 须支持 `FormatSupport::Storage`），不支持返回 `Unsupported` | v0.9-r40（5.10） |
| Q-139 | `Cube`/`CubeArray` 视图用于 `StorageTexture`、渲染附件或清屏在 D3D12 下无原生 UAV/RTV/DSV 维度对应 | 明确 `Cube`/`CubeArray` 视图仅用于着色器采样；对 `Cube` 纹理写入/存储须创建 `Texture2D`/`Texture2DArray` 视图（否则 `InvalidArgument`） | v0.9-r40（5.7、5.10、5.14） |
| Q-140 | 3.3 与 4.9 遗漏 `RayTracingPipeline` 引用 `Shader`/`Layout` 及 `ShaderBindingTable` 引用 `RayTracingPipeline` 的销毁拒绝约束 | 在 3.3、5.17 与 4.9 同步补齐光追管线与 SBT 的引用销毁拒绝规则（`ValidationFailed`） | v0.9-r40（3.3、5.17、4.9） |
| Q-141 | 5.7 `BindingType::AccelerationStructure` 缺失能力位错误码表述模糊，且 5.3 跨绑定点复用原管线切回活跃绑定点缺少显式提示 | 5.7 明确缺 `rayTracing`/`rayQuery` 返回 `Unsupported`、非法阶段或 `None` 返回 `ValidationFailed`；5.3 补明跨绑定点更新前须再次调用 `SetPipeline` | v0.9-r40（5.3、5.7） |
| Q-142 | 5.10 与附录 D 规则 4 未区分“物理同字节数但 D3D12 不支持跨 Typeless 家族重解释（如 `RGBA8Unorm` ↔ `R32Uint`）”的失败码 | 明确物理兼容但当前后端不支持该跨家族 `allowedViewFormats` 组合时 `CreateTexture` 返回 `Unsupported` | v0.9-r41（5.10、附录 D） |
| Q-143 | `ShaderBindingTable::GetBuffer()` 返回的内部缓冲缺少受管槽位销毁保护及回读所需的 `CopySrc` 用途保证 | 在 3.2、5.17 与 4.1 纳入受管槽位保护（`Destroy` 返回 `ValidationFailed`）并明确其内部含 `BufferUsage::CopySrc` | v0.9-r41（3.2、5.17、4.1） |
| Q-144 | `CopyAccelerationStructure(Clone)` 后对 `dst` 执行 `Update` 时，若 `dst` 创建期几何描述与 `src` 不同会导致元数据校验错位 | 明确 `Clone` 时 `dst` 同步继承 `src` 运行时几何结构、图元数与 `instanceCount`（`TopLevel` 须 `dst.maxInstanceCount >= src` 当前实例数） | v0.9-r41（5.16、4.18） |
| Q-145 | 手动屏障模式下瞬态池纯别名屏障插在“首次使用事件”之前，晚于调用者的 `Undefined → target` 显式 `ResourceBarrier`，触发 Vulkan/D3D12 布局转换竞争 | 明确手动模式下纯别名内存屏障须插入在复用资源于 IR 中的首次显式 `ResourceBarrier` 或首次使用事件（取较早者）之前 | v0.9-r42（5.15、4.17） |
| Q-146 | `RenderPassAttachment::resolveView` 在深度/模板解析时漏检源 `depthStencil.view` 的 `Sampled` 用途，且未声明 D3D12 `EndRenderPass` 内部临时状态适配豁免 | 补齐深度/模板隐式解析要求源 `view` 声明 `TextureUsage::Sampled`，并明确 D3D12 在 `EndRenderPass` 内部完成临时状态适配并于结束前恢复 | v0.9-r42（5.3、5.10、4.2、附录 A） |
| Q-147 | `CreateTexture` 未禁止 `sampleCount > 1` 时声明 `TextureUsage::Storage`，与 D3D12/Metal 创建期硬约束冲突 | 在 5.10 明确 `sampleCount > 1` 时禁止声明 `TextureUsage::Storage`（返回 `InvalidArgument`） | v0.9-r42（5.10） |
| Q-148 | `VertexAttribute::format` 校验漏掉排除 sRGB 及不支持的顶点硬件格式（如 D3D12/Metal `BGRA8Unorm`） | 收紧 5.8 校验为 `!compressed && !depth && !stencil && !srgb && bytesPerBlock > 0`，不支持的顶点硬件格式返回 `Unsupported` | v0.9-r42（5.8） |
| Q-149 | 4.20 自动屏障表将 `BuildAccelerationStructure(Build)` 与 `CopyAccelerationStructure` 目标的 `before` 仅写为 `Undefined`，遗漏原地重建 WAR/WAW 同步 | 补全两者的 `before` 状态为 `Undefined / AccelerationStructureRead / AccelerationStructureWrite` | v0.9-r42（4.20） |
| Q-150 | 5.16 契约 3 仍限定 `Update` 仅作用于 `Build` 过的 `dst`，与契约 5（Q-144）冲突，且 `Clone` 后首次 `Update` 传空沿用语义未定义 | 契约 3 同步为“曾 `Build` 或 `Clone` 过的 `dst`”，明确 `Clone` 不继承输入缓冲句柄，首次 `Update` 须显式提供有效缓冲 | v0.9-r42（5.16） |
| Q-151 | 4.18 `Queue::Submit` 预更新 AS 水位未明确纳入 C-47 提交期校验失败回滚范围 | 在 4.18 明确提交失败回滚时同步恢复本批预更新的 AS 水位与 `Clone` 继承元数据 | v0.9-r42（4.18） |
| Q-152 | 5.3 允许在 `QueueType::Compute` 队列录制 `PipelineStatistics` 查询，与 D3D12 仅允许 `DIRECT` 队列录制管线统计的硬性约束冲突 | 收紧 `QueueType::Compute` 仅支持 `Timestamp` 查询，明确 `PipelineStatistics` 仅限 `QueueType::Graphics` 队列录制 | v0.9-r43（5.3、5.12） |
| Q-153 | 5.3 `BeginRenderPass` 隐含允许同一 Pass 内附件尺寸不一致，与 D3D12 `OMSetRenderTargets` 硬性约束冲突 | 要求同一 `RenderPassDesc` 全部有效附件在对应 mip 层具有完全相同的 `(width, height)`（不一致返回 `InvalidArgument`） | v0.9-r43（5.3） |
| Q-154 | 5.1 允许 Vulkan/Metal `minBufferCopyOffsetAlignment` 为 1，导致 `StencilOnly`/`D16Unorm` 传入非 4 字节对齐 `bufferOffset`，违反 Vulkan `VkBufferImageCopy` 4 字节硬约束 | 明确 Vulkan/Metal 下 `minBufferCopyOffsetAlignment >= 4`，并在 5.3/5.5/5.6 补充深度/模板拷贝与回读 `bufferOffset` 须满足 4 字节对齐 | v0.9-r43（5.1、5.3、5.5、5.6） |
| Q-155 | 5.8 遗漏 `PipelineType::Compute` 对 `Caps.computeShader == true` 及 `workgroupSize` 超限返回 `Unsupported` 的显式校验 | 补齐 5.8 `PipelineType::Compute` 能力位与上限返回 `Unsupported` 校验（对齐 Q-59） | v0.9-r43（5.8） |
| Q-156 | 物理分离 `include/` 与 `src/` 增加跨模块维护与跳转成本 | 约定按模块就近放置（`.h`/`.cpp` 同目录共存，`engine/rhi/{core,platform,backends}/`）+ 统一 `-I.` 包含路径，由 CI 正则扫描守卫分层边界 | v1.1（2.1） |
| Q-157 | Vulkan 窗口呈现缺少 WSI 扩展注入、表面所有权顺序与非阻塞呈现信号量约定 | 平台层引入 `WindowHost` / `vulkan_wsi` 并将所需扩展经 `DeviceDesc` 注入；各后端经 `Device::CreateSwapChain` 创建交换链，`SwapChain` 托管 `VkSurfaceKHR` 时保证先销交换链再销表面；`Submit` 关联 GPU 二元 `renderFinished` 信号量供 `vkQueuePresentKHR` 等待 | v1.1（2.1、5.9） |
| Q-158 | 桌面端 `BGRA8Unorm` + `IDENTITY` + `OPAQUE` 硬编码在 Android/Adreno 移动端可能不被表面支持或触发 `SUBOPTIMAL` | 交换链创建前强制查询 `SurfaceFormats` 与 `SurfaceCapabilities`，不支持请求格式时回退至表面实际支持格式（如 `RGBA8Unorm`），并按 `currentTransform` 与 `supportedCompositeAlpha` 协商参数 | v1.1（5.9、附录 A） |
| Q-159 | Adreno 840 + GLFW FIFO 实机运行第 4 帧时，非阻塞 `AcquireNextImage(acq, 0)` 返回 `VK_NOT_READY`（`VkResult=1`）导致渲染循环误中止 | 4.4 推荐帧循环改为有限阻塞超时（如 `1s`）；Vulkan 平台层将 `VK_NOT_READY`/`VK_TIMEOUT` 统一映射为 `Timeout` 且仅在 `VK_SUCCESS` 推进信号量游标；主循环对 `Timeout`/`NotReady` 跳过重试 | v1.1（5.9、4.4） |
| Q-160 | 两阶段 IR 模型下 `UploadManager::Flush` 若在录制期释放暂存缓冲，会导致 `Submit` 录制 `vkCmdCopyBuffer` 访问已销毁缓冲 | 明确 `Flush` 暂存缓冲必须延迟至 `Queue::Submit` 完成后再按队列时间线水位挂入 4.1 延迟销毁队列 | v1.1（4.4、4.5） |
| Q-161 | Vulkan 1.1/1.2 驱动或旧版 Loader 不识别 `Vulkan13Features` 导致无 RenderPass 管线创建失败，且笼统报错不利于真机排障 | 优先走 Vulkan 1.2/1.3/1.4 Core，低于 1.3 时自动回退启用 `VK_KHR_dynamic_rendering` / `VK_KHR_synchronization2` / `VK_KHR_timeline_semaphore` 及 `*KHR` 入口；管线创建报错附带 `VkResult`/`apiVersion`/`dynamicRendering`/格式诊断 | v1.1（4.7、附录 A） |
| Q-162 | 异步管线编译任务闭包按值捕获缓存条目 `std::shared_ptr` 与 `future` 形成强引用环导致关闭期泄漏 | 规定异步管线后台任务仅通过 `std::weak_ptr` 引用缓存条目，消除引用环 | v1.1（4.13） |
| Q-163 | GPU-Driven 剔除后固定 `maxDrawCount` 的 `DrawIndexedIndirect` 会对大量 `instanceCount=0` 空槽做冗余遍历，且 Vulkan 1.1/1.2 入口差异需统一封装 | 新增 `Caps.multiDrawIndirectCount`（`C-45` 强制要求 `indirectDraw=true`）与 `CommandList::DrawIndexedIndirectCount`，Vulkan 优先走 1.2 Core `vkCmdDrawIndexedIndirectCount` 并自动回退 `VK_KHR_draw_indirect_count`，不支持时由上层无缝回退至 `DrawIndexedIndirect`（闭合 `RA-R-02`） | v1.4（5.1、5.3、6、附录 A） |
| Q-164 | 上层需以零阻塞方式回读 GPU 统计缓冲（如可见/剔除计数），若另设一套新回读接口会破坏统一 `ReadbackTicket` 水位语义 | 直接扩展 `ReadbackDesc` 新增 `srcBuffer`/`srcOffset`/`srcSize` 字段复用 `ReadbackManager::Enqueue → Submit → Register → WaitFor` 契约，支持每帧槽以 `timeoutNs == 0` 零停顿收割 | v1.4（4.5、5.6） |
| Q-165 | 移动 GPU（如 Adreno 840 / Turnip）普遍原生支持 `VK_KHR_acceleration_structure` + `VK_KHR_ray_query` 但不提供 `VK_KHR_ray_tracing_pipeline`；原 Q-58 强制 `rayQuery ⇒ rayTracing` 导致真机硬件 RayQuery 软阴影被禁用 | 将加速结构（创建/构建/更新/压缩/拷贝/屏障/TLAS 绑定）门控从 `Caps.rayTracing` 放宽为 `Caps.rayTracing || Caps.rayQuery`，`RayTracingPipeline`/SBT/`DispatchRays`/`rayTracingIndirect` 仍由 `Caps.rayTracing` 严格门控；`C-45` 更新为 `rayQuery ⇒ bufferDeviceAddress`、`rayTracingUpdate/Compaction ⇒ (rayTracing || rayQuery)` | v1.5（4.16、5.0、5.1、5.2、5.7、C-45、附录 A） |

### 10.2 遗留问题（v1.0 以后）

以下议题在 v1.0 冻结范围之外，待后续版本按前置条件评估引入（原 R-01 瞬态别名池、R-02 BindlessHeap、R-05 光追与网格着色均已在 v1.0 中关闭并落地）。

| 编号 | 问题 | 待定内容 | 前置条件 |
| --- | --- | --- | --- |
| R-03 | 多 GPU / 设备组 | 跨设备资源复制与同步语义 | 有明确业务需求 |
| R-04 | C ABI 绑定 | 句柄 ABI、错误码映射、回调约定 | 引擎边界确认 |
| R-06 | 跨队列时间戳校准 | 是否提供统一时钟接口 | 查询数据表明存在跨队列比较需求 |
| R-07 | 管线缓存多进程共享 | 分片、并发写、安全校验 | 启动耗时成为瓶颈时 |
| R-08 | DXIL/MSL 反射能力差异 | DXIL/MSL 的顶点输入、push constant、光追负载/属性大小反射不完整时的降级规则 | 第二/第三后端接入时验证 |
| R-09 | 纯 Vulkan 1.1 老旧移动端降级路径 | 不支持 `VK_KHR_dynamic_rendering`/`synchronization2`/`timeline_semaphore` 的 Android 10–12 老设备降级方案（传统 `VkRenderPass`/`VkFramebuffer` 缓存 + Sync1 + `VkFence` 模拟时间线） | 明确需要覆盖 Android 10–12 存量老机型时启动 |

---

## 附录 A 后端差异与映射要点

| 概念 | Vulkan | D3D12 | Metal | RHI 约束 |
| --- | --- | --- | --- | --- |
| 资源状态 | `VkImageLayout` / `VkAccessFlagBits` | `D3D12_RESOURCE_STATES` | `MTLResourceUsage`（无持久状态） | RHI 用 `ResourceState` 抽象；Metal 后端将状态转为 hazard tracking |
| 显式屏障 | `vkCmdPipelineBarrier` | `ResourceBarrier` | 无（自动或 `MTLFence`） | 自动模式统一发射；手动模式仅在后端支持时生效 |
| 描述符 | DescriptorSet + Pool | DescriptorHeap | ArgumentBuffer / 直接绑定 | `BindingSet` 为不可变快照 |
| 渲染通道 | Vulkan 1.3/1.4 Core `dynamicRendering`（<1.3 自动回退 `VK_KHR_dynamic_rendering` + `*KHR` 入口；纯 1.1 无扩展老机型见 R-09） | `OMSetRenderTargets` | RenderPassDescriptor | `RenderPassDesc` 统一 |
| 时间线同步 | Vulkan 1.2+ Core Timeline Semaphore + 1.3+ Core Sync2（<1.3 自动回退 `VK_KHR_timeline_semaphore` / `VK_KHR_synchronization2` + `*KHR` 入口） | `ID3D12Fence` | `MTLSharedEvent` | `Fence` + `FenceValue` |
| 命令缓冲 | `VkCommandBuffer` | `ID3D12GraphicsCommandList` | `MTLCommandBuffer` | `CommandList`，可并行录制 |
| 内存类型 | Memory Heap + Type | Heap Type | StorageMode | `MemoryType` 三分类；后端自行选择具体 heap |
| 交换链 | `VkSwapchainKHR`（协商 `SurfaceFormats`/`preTransform`/`compositeAlpha`；GPU 二元信号量呈现；`VK_NOT_READY`/`VK_TIMEOUT` → `Timeout`） | DXGI SwapChain | `CAMetalLayer` | 平台层提供 `nativeSurface` 后由后端经 `Device::CreateSwapChain` 创建并交给 Device；`PresentMode` 统一 FIFO/Mailbox/Immediate；FIFO 推荐有限阻塞超时 |
| 着色器字节码 | SPIR-V | DXIL | MSL | 由 `Caps.shaderLanguage` 声明，渲染器按后端提供；RHI 不转换 |
| 绕序与正面 | 视口 Y 向下（默认）；NDC Y 向下 | 视口 Y 向下；NDC Y 向上 | 视口 Y 向下；NDC Y 向上 | `FrontFace` 语义按"窗口坐标 Y 向下"定义；NDC Y 方向差异由后端翻转，禁止渲染器感知 |
| 深度范围 | `[0,1]`（可配） | `[0,1]` | `[0,1]` | 统一 `[0,1]`；三大后端原生一致，无需额外转换（见 1.3 约定 7） |
| 光栅化差异 | 线框/点模式需 `fillModeNonSolid`；深度钳制需 `depthClamp`；宽线需 `wideLines` | 支持 `D3D12_FILL_MODE_WIREFRAME`，不支持 `PolygonMode::Point`（`Caps.pointFillMode=false`）与宽线（`Caps.wideLines=false`） | 支持 `depthClampEnable=true`（`MTLDepthClipModeClamp`）；线框支持 `MTLTriangleFillModeLines`，不支持 `PolygonMode::Point` 与宽线 | `PolygonMode::Line`/`Point`、`depthClampEnable`、`lineWidth != 1.0f` 分别需对应 Caps；不支持时返回 `Unsupported` |
| Pass 外清屏 | 以空 Dynamic Rendering / RenderPass（`LOAD_OP_CLEAR` + `STORE_OP_STORE`）实现（避免 `vkCmdClear*` 强制要求 `TRANSFER_DST` 用途与布局） | `ClearRenderTargetView` / `ClearDepthStencilView` | 无独立命令；以空 `MTLRenderCommandEncoder`（`MTLLoadActionClear` + `MTLStoreActionStore`）模拟 | `ClearRenderTarget`/`ClearDepthStencil` 统一在 RenderPass 外调用 |
| 缓冲填充（ClearBuffer） | `vkCmdFillBuffer`（Graphics/Compute/Transfer 队列原生支持 32 位值） | Direct/Compute 队列仅在缓冲声明 `BufferUsage::Storage` 且处于自动模式时可使用 `ClearUnorderedAccessViewUint` 或 Compute 着色器；其余情况（仅声明 `CopyDst`、手动模式 `CopyDst` 状态或 Copy 队列）统一由内部暂存缓冲分块 `CopyBufferRegion` 模拟，原生兼容 `COPY_DEST` 且无需 `ALLOW_UNORDERED_ACCESS` | `MTLBlitCommandEncoder::fillBuffer` 仅支持单字节 `uint8_t`；4 字节相同直接调用，非同字节 32 位值由 Compute 着色器或暂存拷贝模拟 | `ClearBuffer` 仅限 `GpuOnly` 缓冲，4 字节对齐；手动模式便携状态统一为 `CopyDst` |
| 边界色 | 仅黑/白（默认）；任意色需 `EXT_custom_border_color` | 任意 RGBA | 仅支持透明黑/不透明黑/不透明白，不支持任意 RGBA（`Caps.customBorderColor=false`） | `BorderColor::Custom` 需 `Caps.customBorderColor`，否则返回 `Unsupported` |
| 存储缓冲范围 | `maxStorageBufferRange` | Raw/Structured Buffer 受 2GB（`2^31` 字节）/根描述符限制；纹素缓冲受 `D3D12_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP` 元素数限制 | 受 `maxBufferLength` 约束 | `Caps.maxStorageBufferRange`/`maxUniformBufferRange` 暴露；超限拒绝 |
| GPU 查询 | `VkQueryPool` + `vkCmdWriteTimestamp`（纯 Transfer 队列开启 `Caps.timestampAtBlit` 时须基于 Vulkan 1.2 `hostQueryReset` 以 `vkResetQueryPool` 实现 `ResetQueryPool`，不支持时 `timestampAtBlit` 必须置 `false`） | `ID3D12QueryHeap` | `MTLCounterSampleBuffer` | `QueryPool`；时间戳频率由 Caps 给出 |
| 管线缓存 | `VkPipelineCache` | `ID3D12PipelineLibrary` / cached blob | `MTLBinaryArchive` | `Get/SetPipelineCacheBlob`；blob 后端私有 |
| 异步管线 | 线程内编译 + 延迟绑定 | 线程内 PSO 流式创建 | `MTLBinaryArchive` / 延迟编译 | 统一 `Compiling → Ready` 状态 |
| 多采样解析 | RenderPass resolve / `vkCmdResolveImage`（颜色）；深度/模板 `SampleZero` 解析经 `VK_KHR_depth_stencil_resolve` 或着色器模拟（`vkCmdResolveImage` 不支持深度/模板） | `ResolveSubresourceRegion`（颜色，`D3D12_RESOLVE_MODE_AVERAGE`，支持局部偏移与区域）；`ResolveSubresourceRegion` 原生不支持 `SampleZero`（仅支持 `MIN`/`MAX` 等），深度/模板 `SampleZero` 解析须由着色器（`Texture2DMS::Load(..., 0)`）模拟（模板平面写出依赖 `PSSpecifiedStencilRefSupported` 或按 bit 多 Pass 模板写出回退，均不可用时 `Caps.depthResolve` 须置 `false`） | `MTLRenderPassAttachmentDescriptor.resolveTexture`（深度/模板支持 `MTLMultisampleDepthResolveFilterSample0`；显式解析由独立解析 Pass 或 Compute 模拟） | `resolveView` 隐式 + `ResolveTexture` 显式（深度隐式/显式解析源纹理均须声明 `Sampled`/`DepthStencil` 用途以支持空 Pass/着色器模拟，D3D12 `EndRenderPass` 内部完成临时状态适配并恢复）；颜色默认 Average，深度/模板统一 `SampleZero` |
| 适配器/设备创建 | `vkEnumeratePhysicalDevices` + `vkCreateDevice` | DXGI Factory + `D3D12CreateDevice` | `MTLCreateSystemDefaultDevice` | `EnumerateAdapters` + `CreateDevice`；Metal 单设备但仍走同一流程 |
| Bindless | descriptor indexing（`descriptorIndexing`） | 描述符堆 + 非连续描述符表 | argument buffer | `BindlessHeap`；不支持时回退逐绑定 BindingSet |
| 内存别名 | `VkDeviceMemory` 别名 + 内存屏障 | placed resource + alias barrier | `MTLHeap` | `TransientResourcePool`；`Caps.memoryAliasing` 为前置 |
| 加速结构 | `VK_KHR_acceleration_structure`（BLAS/TLAS） | `BuildRaytracingAccelerationStructure` + AS buffer | 本版本不接入 | `AccelerationStructure`；`Caps.rayTracing || Caps.rayQuery` 为前置；TLAS 实例布局由 RHI 定义 |
| 光追管线/SBT | `vkCmdTraceRaysKHR` + SBT buffer | `DispatchRays` + shader identifier + SBT | 本版本不接入；回退 CPU/顶点管线 | `RayTracingPipeline` + `ShaderBindingTable`；SBT 布局由 RHI 计算 |
| 光追间接分发 | `vkCmdTraceRaysIndirectKHR`（原生支持 3×uint32 间接缓冲） | `ExecuteIndirect`（要求 104B `D3D12_DISPATCH_RAYS_DESC`；后端须以前置 Compute 着色器将 3×uint32 与 SBT 地址拼装至内部缓冲并保存/恢复 Compute 绑定点状态） | 本版本不接入；回退 CPU/顶点管线 | `DispatchRaysIndirect`；`Caps.rayTracingIndirect` 为前置，`args` 须声明 `Indirect | Storage` |
| 网格着色 | `VK_EXT_mesh_shader`（Mesh/Task 阶段） | `DispatchMesh` + MS/AS 阶段 | 本版本不接入（Metal 3 已支持 mesh shader，后续按 Caps 评估）；回退顶点管线 | `PipelineType::Mesh`；`Caps.meshShader/taskShader` 为前置 |
| 网格间接分发 | `vkCmdDrawMeshTasksIndirectEXT` | `ExecuteIndirect` + `DispatchMesh` | 本版本不接入；回退顶点管线 | `DispatchMeshIndirect`；`Caps.meshShaderIndirect` 为前置 |
| 间接计数绘制 | Vulkan 1.2+ Core `vkCmdDrawIndexedIndirectCount`（<1.2 自动回退 `VK_KHR_draw_indirect_count` + `*KHR` 入口） | `ExecuteIndirect`（传入 `pCountBuffer`） | `MTLIndirectCommandBuffer`（ICB） | `DrawIndexedIndirectCount`；`Caps.multiDrawIndirectCount` 为前置，不支持时上层回退 `DrawIndexedIndirect` |

---

## 附录 B 错误码与处理建议

| 错误码 | 典型原因 | 建议处理 |
| --- | --- | --- |
| `InvalidArgument` | 描述缺字段、尺寸为 0、数组越界 | 修正调用；Debug 层应指出具体字段 |
| `InvalidHandle` | 句柄为 `{}` 或索引越界 | 检查对象是否创建成功 |
| `StaleHandle` | 资源已销毁或槽位被复用 | 上层生命周期管理有误；禁止重试 |
| `ForeignHandle` | 句柄来自其他 Device | 检查 Device 归属；重建资源 |
| `InvalidState` | 状态机不允许当前操作 | 修正调用顺序（Begin/End/Reset/Submit） |
| `OutOfMemory` | 显存/暂存耗尽 | 降低分辨率、拆分批次、回收缓存 |
| `Unsupported` | 后端能力未开启或超出 `Caps` 硬件上限 | 走回退路径、降级参数或禁用该特性 |
| `DeviceLost` | 驱动重置、GPU 挂起 | 销毁并重建 Device 与全部资源 |
| `ValidationFailed` | 契约违规、布局不匹配 | 修复调用；不可在 Release 依赖该路径 |
| `NotReady` | 回读未完成、异步创建未就绪 | 延迟读取/轮询，禁止忙等 |
| `Timeout` | 等待超时 | 检查是否有未提交工作；避免无限等待 |
| `ShaderCompileFailed` | 字节码/入口点/管线状态不匹配 | 查看编译日志；修正着色器或状态 |
| `AlreadyInUse` | CommandList 仍被 GPU 使用 | 等待对应 `SubmissionToken` 完成 |
| `SwapChainOutOfDate` | 窗口尺寸变化、平台表面失效 | `Resize` 后重建并重新 `AcquireNextImage`；不视为致命错误 |
| `InternalError` | 后端内部不可恢复错误（如状态表损坏、不变量被破坏） | 与 `DeviceLost` 同属致命错误，进入 Device 错误状态；按设备重建协议处理 |

---

## 附录 C 版本变更记录

| 版本 | 变更 |
| --- | --- |
| v0.1 | 初始草案：分层、核心对象、最小接口 |
| v0.2 | 引入句柄代际、延迟销毁水位、两阶段屏障、上传契约、契约矩阵与里程碑 |
| v0.3 | 补齐公共类型与位标志；新增 `BufferView`/`TextureView`、`ReadbackManager`、`DebugLayer`；新增帧模型、多队列 `waitTokens`、管线/绑定集缓存与测试矩阵 |
| v0.4 | 新增 `QueryPool`（时间戳/遮挡/管线统计）、`Stats` 快照、异步管线编译、管线缓存持久化、设备丢失恢复协议；契约至 C-26、验收至 T-17、里程碑至 M7 |
| v0.5 | 修正延迟销毁跨队列水位比较（Q-11）；新增适配器枚举/设备创建/`Shutdown`（Q-12）、MSAA 解析（Q-13）、动态状态、多顶点缓冲、`allowedViewFormats`、拷贝对齐 Caps；拆分 `ShaderStage`/`ShaderStageFlags`（Q-14）；契约至 C-32、验收至 T-21 |
| v0.6 | 新增 `BindlessHeap`（Q-15～Q-17）与 `TransientResourcePool` 帧内别名（Q-18）；契约至 C-38、验收至 T-25、里程碑至 M8 |
| v0.7 | 新增 `AccelerationStructure`（Q-19/Q-20）、`ShaderBindingTable`（Q-21）、`RayTracingPipeline` 与网格着色管线（Q-22）；契约至 C-44、验收至 T-29、里程碑至 M9 |
| v0.8 | 完整性修订（Q-23/Q-24）：补齐 AS 压缩尺寸查询、`SwapChainOutOfDate`、压缩格式、光追/网格 Caps 上限，移除未覆盖的几何/曲面细分位 |
| v0.9 | 可实施性修订（Q-25～Q-34）：`SubmissionToken` 值语义化（C-46）、显式录制/提交 IR 边界（C-47）、`Caps` 完整性与 `kUnlimited` 哨兵（C-45/C-51）、写后写屏障（C-48）、光追签名修复（C-49）、Bindless 4 数组 ABI（C-50）、SwapChain 注册与 `PresentMode`（C-52）；契约至 C-52、验收至 T-37 |
| v0.9-r1～r43 | 逐项跨后端可实施性勘误（Q-35～Q-155）：闭合 Vulkan/D3D12/Metal 规范边界与校验细节，涵盖 `PrepareForPresent`、只读深度/模板附件（C-53）、深度/模板 `aspect` 分离传输（C-54）、`MapBuffer`/`UnmapBuffer`（C-55）、`DeclarePasses` 与手动模式纯别名屏障时机、三类队列命令与查询权限矩阵、直接拷贝/回读硬性对齐下限、子资源粒度自动屏障、Bindless 跨堆校验与手动屏障边界、AS `Clone`/`Compact`/`Update` 水位与回滚、D3D12 隐式解析与 `DispatchRaysIndirect` 映射等；契约至 C-55、验收至 T-40、决策至 Q-155 |
| v1.0 | 正式冻结发布：基于 v0.9-r43 实施基线完成文档整理与规范化，移除开发期增量勘误堆叠与内联版本号噪声，保持全部接口签名、契约（C-01～C-55）、验收项（T-01～T-40）与决策记录（Q-01～Q-155）完整不变 |
| v1.1 | Vulkan 实机验证修订（Q-156～Q-162、新增 R-09）：基于 Null 契约测试与 Vulkan（Mesa Lavapipe + Adreno 840 Vulkan 1.4.363 + GLFW/X11）彩色三角形端到端跑通经验，补充扁平目录布局约定（2.1）、WSI 扩展/表面所有权与移动端 `SurfaceFormats`/`preTransform`/`compositeAlpha` 协商（5.9）、FIFO 有限阻塞超时与 `VK_NOT_READY`→`Timeout` 映射（5.9/4.4）、两阶段 IR 上传暂存回收时机（4.4）、Vulkan 1.3/1.4 Core 与 1.1/1.2 `*KHR` 扩展回退及管线失败诊断（4.7/附录 A）、异步管线 `weak_ptr` 防泄漏（4.13），并在 10.2 登记纯 Vulkan 1.1 老机型降级项 R-09 |
| v1.2 | Vulkan M1～M9 高阶特性全量落地：在 `engine/rhi/backends/vulkan/`（新增 `vk_bindless_rt.cpp`）补齐 `VulkanBindlessHeap`（`VK_EXT_descriptor_indexing` 四子表动态索引 + `VK_EXT_robustness2` `nullDescriptor`）、`VK_KHR_acceleration_structure`（BLAS/TLAS 构建/在线更新/压缩查询与 `Compact` 拷贝 + `C-47` 提交期原子回滚）、`VK_KHR_ray_tracing_pipeline` + `ShaderBindingTable`（含 `shaderRecordEXT` 局部数据写入与 `UpdateLocalData`）+ `VK_KHR_ray_query`、`VK_EXT_mesh_shader`（Task/Mesh 管线与直接/间接分发）、轻量 SPIR-V 二进制反射、后台线程真异步管线编译 `CreatePipelineAsync`、`VK_EXT_custom_border_color`、`VK_EXT_vertex_attribute_divisor`、`VK_KHR_depth_stencil_resolve`、多计数器 `PipelineStatistics` 解包，以及 `VK_LAYER_KHRONOS_validation` + `VK_EXT_debug_utils` 调试层桥接，在 `test_vulkan_backend` 开启官方验证层实现 393 项断言零报错通过 |
| v1.3 | 文档体系重整（方案 A）：将原《图形API 设计文档》中属于 `engine/rhi/core` 的规范正文收口至本文——5.3 `CommandListState` 对齐代码基线（`ReadyForBegin` 别名、`InsideRenderPass`）并补齐 `CommandListLevel` / `ExecuteSecondary` 主次级命令列表规则；新增 5.19 `CommandContext` / `DescriptorCache` / `ResourcePool`；4.2 新增 `ResourceState` 跨 API（D3D12 / Vulkan Sync2 / Metal）映射表；4.3/4.9/4.10 补齐相应多线程、生命周期与线程安全条目。原文档更名为《渲染架构设计文档》并只保留 `engine/renderer/` 层内容；新增跨文档编号命名空间约定（`RHI-` / `RA-` / `WIN-`）。接口签名与既有契约编号不变 |
| v1.4 | 新增 `Caps.multiDrawIndirectCount` 与 `CommandList::DrawIndexedIndirectCount`（对应 Vulkan 1.2 `vkCmdDrawIndexedIndirectCount` + `*KHR` 回退与 Null 后端校验，闭合 `RA-R-02`）；扩展 `ReadbackDesc` 支持 `srcBuffer` / `srcOffset` / `srcSize` 异步 Buffer-to-Buffer 回读，支撑高层非阻塞 GPU 统计计数回读 |
| v1.5 | 实机 Adreno 840（Turnip Mesa 26.3.1）+ Lavapipe + GLFW/Termux:X11 双端验证修订（Q-165）：将 `Caps.rayQuery` 与加速结构操作从 `Caps.rayTracing`（`VK_KHR_ray_tracing_pipeline`）解耦（更新 `C-45`、5.0/5.1/5.2/5.7 与 Null/Vulkan 双后端），使 Adreno 840 真机原生跑通 BLAS 压缩、TLAS 动态更新与 Compute RayQuery 软阴影；修复 `vk_convert.cpp` `ToVkBlendFactor` 枚举强转错位（`SrcAlpha`/`OneMinusSrcAlpha` 误映射为 `DST_COLOR`/`ONE_MINUS_DST_COLOR` 导致 HUD 与半透明 `BLEND` 混合失真）；修复 `vk_device.cpp` `InternAdapterName` 在多 ICD 枚举时的 `std::vector` 重分配悬垂指针（改用 `std::deque`）；修正 `test_vulkan_backend` 中 `PipelineStatistics` 查询范围使其仅包裹 RenderPass 内 `Draw`（消除 Lavapipe `EndRenderPass` 内部 MSAA Resolve 三角形污染 `clipperPrimitivesOut`） |

## 附录 D 压缩与深度格式

| 类别 | 格式 | Format 枚举值 | 使用前提 |
| --- | --- | --- | --- |
| 压缩 | BC1/BC3/BC4/BC5、BC6H、BC7 | `BC1Unorm`、`BC3Unorm`、`BC4Unorm`、`BC5Unorm`、`BC6HUFloat`、`BC7Unorm` | 桌面后端通常支持；必须 `QueryFormatSupport` 含 `Sampled` |
| 压缩 | ASTC 块族（4x4、6x6、8x8 等） | `ASTC4x4Unorm`、`ASTC6x6Unorm`、`ASTC8x8Unorm`（当前枚举为最小集合，其余块尺寸按需追加并同步 `GetFormatInfo`） | 移动/Metal 常见；桌面需扩展 |
| 压缩 | ETC2 / EAC | `ETC2RGB8Unorm`、`ETC2RGBA8Unorm`、`EACR11Unorm`、`EACRG11Unorm` | 移动/OpenGL ES 常见 |
| 深度 | `D16Unorm` | `D16Unorm` | 阴影/低精度深度 |
| 深度 | `D24UnormS8Uint` | `D24UnormS8Uint` | 兼容性优先，常见默认 |
| 深度 | `D32Float` | `D32Float` | 高精度深度，不支持模板 |
| 深度 | `D32FloatS8Uint` | `D32FloatS8Uint` | 高精度 + 模板；部分后端需分离平面 |

规则：

1. 压缩格式的 `FormatSupport` 必须包含 `Sampled`（或 `Storage`，若后端支持）才可使用；不支持时由上层降级为未压缩格式。
2. 深度格式必须检查 `DepthStencil`；作为采样资源时还需检查 `Sampled`。组合深度/模板格式按单平面传输时，`GetFormatInfo` 约定：`D24UnormS8Uint` 的 `DepthOnly` 为 4 字节（低 24 位深度 + 8 位填充，对齐 Vulkan 与 D3D12 `R24_UNORM_X8_TYPELESS`）、`D32FloatS8Uint` 的 `DepthOnly` 为 4 字节，两者的 `StencilOnly` 均为 1 字节，传 `All` 时 `bytesPerBlock == 0`。
3. srgb 与非 srgb 视为不同格式，不得隐式转换；需要转换时创建 `TextureView` 并显式声明。
4. 格式重解释（如 `RGBA8Unorm` ↔ `R32Uint`）仅在 `TextureViewDesc.format` 属于 `TextureDesc.allowedViewFormats` 时允许（跨 DXGI Typeless 家族等重解释受当前后端支持度约束，不支持时 `CreateTexture` 返回 `Unsupported`），Debug 层校验，Release 下未定义。
5. 压缩纹理的基础尺寸（mip 0）及子区域偏移须满足块对齐要求，末尾小 mip（如 `2×2`、`1×1`）允许拷贝/上传区域满足 `offset + extent == 当前 mip 尺寸`；上传 `rowPitch` 以块行计算并按 `bytesPerBlock` 对齐，块字节数与块宽高一律通过 `GetFormatInfo` 查询，由调用者或 UploadManager 校验，不得硬编码。

---

## 附：文档维护约定

- 接口语义变更必须同步更新第 5 章与第 6 章契约矩阵；只改伪代码不改契约视为未完成。
- 新增机制必须给出：不变量、失败模式、可验证方式（单测/CI/验证层）。
- 每次版本升级在附录 C 记录变更；已评审的强制契约不得在未评审的情况下放宽。
- **文档体系与职责边界**：本文是 `engine/rhi/`（`engine/rhi/core` + `engine/rhi/backends`）接口与契约的**唯一权威来源**（含 5.19 `CommandContext` / `DescriptorCache` / `ResourcePool` 与 4.2 跨 API 屏障映射）；`engine/renderer/` 帧图与渲染器架构见 [渲染架构设计文档.md](./渲染架构设计文档.md)，`engine/rhi/platform/` 窗口/输入/显示见 [平台与窗口设计文档.md](./平台与窗口设计文档.md)。其他文档不得复制本文的接口签名、状态机或映射表，只允许以相对链接引用对应章节。
- **编号命名空间**：三篇文档的 `C-*`/`T-*`/`Q-*`/`R-*`/`M*` 各自独立编号、互不冲突。文档内部引用本文编号时使用裸编号；跨文档引用必须加前缀——`RHI-`（本文）、`RA-`（渲染架构设计文档）、`WIN-`（窗口系统设计文档），如 `RHI-C-48`、`RA-R-03`、`WIN-C-05`。代码注释中的裸编号默认指向所在模块对应文档（`engine/rhi/core`、`engine/rhi/backends` 与 `tests/test_m*` → RHI；`engine/renderer/`、`tests/test_graphics_architecture.cpp`、`tests/test_scene_renderer.cpp` → RA；`engine/rhi/platform/`、`tests/test_window_platform.cpp` → WIN），跨模块引用时同样须加前缀。

