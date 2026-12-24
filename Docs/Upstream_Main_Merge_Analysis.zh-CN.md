# 上游 main 合并分析

## 范围与当前状态

本分析于 2026-12-24 完成。未执行合并、变基、cherry-pick 或分支切换。除本分析文档外，没有改动其他文件。

- main：ed4c978（v0.9.2，新增 F4 设置菜单与可选 VR）
- ACI-CN-Dev：3564a3e（MLAA 热点循环原生化）
- 共同基点：0df6f93
- 分叉情况：main 比共同基点多 11 个提交，ACI-CN-Dev 多 16 个提交
- 写入英文分析前，工作区干净。

只读执行 git merge-tree --write-tree ACI-CN-Dev main 预演，发现 5 处内容冲突和 1 处修改/删除冲突。该命令没有修改当前工作区或分支。

## 上游 main 新增和修改内容

共同基点之后的上游改动主要分为三类。

### 运行方式与用户功能

- 支持直接启动 game.exe、为每次捕获创建独立文件，并在启动时提示缺少 USRDIR。提交 46afd25 和 0cbc982。
- 提供 F4 游戏内设置界面、即时视频设置与保存功能，并加入可选 OpenXR VR、VR 摄像机支持及多处 PPU 钩子。提交 ed4c978。
- 扩展 README 和示例配置，增加窗口模式、各向异性过滤、低于 1.0 的渲染倍率、捕获行为、DXT 解码及 VR 选项。
- 为 VR 摄像机和界面标记、可选 VR 视锥处理、白底选项及更细致的帧节奏增加游戏补丁。

### 渲染、资源占用与错误修复

- d55be67 大幅调整 rsx/vk_draw.c，并新增 rsx/vk_geom.inc。涉及顶点解码、几何批处理、大型缓冲区上传和流式写入、管线与着色器缓存、纹理哈希、纹理格式选项及图像数组处理。
- 5ffc738 改进纹理哈希和 P2P 监听流式套接字的 select 处理。
- f663ae7 增加高帧率下的地形、过场动画、菜单和字幕时间处理，并增加游戏补丁。
- 1490776 修复热扰流效果残留。该修复已在 main 中，本次无需重复移植。
- e2689ae 修复机库更换飞机后徽章消失。

### 上游删除的文档和测试

- d888f62 删除 Docs/Rendering_Fixes.md、P2P 探测程序及其集成测试，并移除部分 README 内容。
- 当前 main 没有第 01–07 阶段性能报告和 test-mlaa.py。这些文件是 ACI-CN-Dev 分支的工作，不应仅因上游缺少它们就视为过时。

## 直接合并冲突

| 路径 | 预演结果 | main 改动 | ACI-CN-Dev 改动 | 建议处理 |
| --- | --- | --- | --- | --- |
| README.md | 内容冲突 | 项目命名、直接启动、F4、VR、新运行选项和捕获文档 | 项目工作流、已验证的性能和配置选项、本地构建背景 | 以 main 的现行用户说明为基础，再补回仍有效的 Dev 选项。说明关闭 F4 或 VR 时哪些配置仍可用。 |
| config.example.ini | 内容冲突 | F4 管理的视频和 VR 选项、其他渲染选项、捕获配置更新 | 性能默认值和 RenderingFixes 选项，包括地形半纹素偏移 | 保留 main 新增的 Video/VR 选项。保留 main 未明确替代且已在 Dev 验证的默认值，尤其 RSX_TXLHALF = 1。整理诊断和性能开关的配置区段与注释，并验证空值、0 和缺省值的解析行为。 |
| gen/ppu_rt.c | 内容冲突 | 由设置控制的实时帧率、场景计时、MLAA 白底钩子，以及菜单和 VR 接入 | MLAA SPURS 重试与超时诊断、vblank 整合、配置和高频日志控制 | 优先保留 main 的设置和界面结构，再仔细移植 Dev 的 MLAA 重试与诊断。连同 PPU 补丁一起检查，明确访客与主机 MLAA 的语义，并复测断线、帧节奏、UI 和 SPURS 提交失败。 |
| rsx/vk_draw.c | 内容冲突 | 大型几何、上传与缓存改造，地形间隙处理，以及着色器和纹理改动 | RSX 描述符与绘制状态缓存、点精灵和地形修复、哈希与管线优化、配置接入 | 以 main 的新几何与渲染结构为基础。只有确认假设仍成立时，才移植 Dev 已验证的树木、地形和描述符绑定优化。不能整文件选一方覆盖另一方。重新比对地形、点精灵、热扰流、爆炸和 MLAA 捕获画面。 |
| rsx/vk_dres.inc | 内容冲突 | 支持图像层的复制与 blit、VR/回写处理和表面版本跟踪 | 依据输入/输出写入版本和模式复用 DRES 图集 | 首先保留 main 的图层和回写正确性。只有验证缓存键覆盖图层、VR 与全部失效/版本更新路径后，才移植 Dev 的 DRES 缓存。 |

预演还报告 Docs/Rendering_Fixes.md 存在修改/删除冲突。main 删除了该文件，Dev 修改了它。建议保留 Dev 版本，或把仍有效的修复拆分为专题文档。README 的更新并未取代其中的渲染和 MLAA 诊断记录。

## 文本可能自动合并但风险较高的部分

没有文本冲突，不表示两边改动互不影响。

| 范围 | 上游改动 | Dev 改动 | 风险与建议 |
| --- | --- | --- | --- |
| SPU reservation 和等待，gen/spu_rt.c / gen/spu_runtime.h | 增加 reservation 序号验证、多行 park、仅在数据变更时唤醒，以及空闲事件等待 | 增加 WaitOnAddress、reservation 验证、短暂自旋和 SPU polling/event 优化 | 把合并后的原子和 reservation 协议作为整体检查。保留强校验与唤醒正确性，并测试 MLAA 完成、多人联机、空闲 CPU 占用和 reservation 密集场景。 |
| 纹理哈希，rsx/vk_draw.c | 宽字哈希和延迟验证/epoch 逻辑 | 粒子纹理快照校验，以及绘制状态和描述符缓存 | 检查大型纹理不会被重复扫描，并验证快照对写入、渲染目标别名、设备变化和帧间复用仍正确。需要 Release 性能复测。 |
| 帧率与场景计时，gen/ppu_rt.c、game/patches.txt | 新设置驱动的帧率控制和多个游戏帧步补丁 | 已有的解锁帧率/UI 行为与 MLAA 补丁、重试 | 针对相同生成游戏版本核验补丁地址及期望机器码。测试 30/60 以上帧率下的模拟速度、标题/菜单/过场节奏和 MLAA 完成状态。 |
| MLAA 代码生成，tools/generate.py | main 没有相应的生成器特化 | tools/mlaa.py 基于已验证任务图像特化三个 spu_task_a 循环，并提供状态等价测试 | 与渲染器改造相对独立，但依赖准确的 spu_task_a 图像字节和生成源码结构。保留哈希保护与回退，在重新生成和最终 Release 构建后重跑测试。 |
| gen/config.c、gen/config.h 和 settings | main 增加配置保存与运行时设置存储 | Dev 增加 tuning/optimization 区段和已测试默认值 | 统一读取优先级、配置写入和默认值。确认 F4 保存不会丢掉 Dev 专有选项，也不会重写本地敏感配置。 |
| game/patches.txt | 增加许多帧节奏、白底和 VR 补丁 | 保留 Dev 原有游戏行为补丁 | 检查是否有重复地址和期望机器码不符。每个补丁都要对应目标 EBOOT 版本。 |
| rsx/vk_xfer.inc | 增加按数组层复制/blit 和表面版本写入 | Dev 的表面版本/DRES 缓存假设与现有传输逻辑 | 验证复制区域、写入 ID 和缓存失效在普通与 VR 路径都正确。测试捕获回放和回写。 |
| SPU lifter，src/spu_lift.cpp | 共同基点之后 main 没有对此文件的改动 | Dev 扩展分派测试，并在代码生成阶段增加 MLAA 特化 | 保留 Dev 的 lifter/生成器改动，重新生成后运行分派与 MLAA 测试。 |

## 重叠较少的改动

- gen/settings.c/.h、rsx/menu.*、rsx/overlay.*、rsx/vr.*、rsx/xr.* 和 rsx/vk_vr.inc 是上游新增功能。Dev 没有对应实现。建议引入后验证依赖关系和启动行为。
- 直接启动和缺失 USRDIR 提示属于上游易用性改进。在协调好路径配置后可与 Dev 本地配置并存。
- main 新增的机库徽章修复没有对应的 Dev 补丁。热扰流修复已在 main 中，不需要再次移植。若渲染测试没有回归，应保留这两项修复。
- 第 05、06 阶段为已否决的试验，其报告仍是有用的历史记录。第 04、07 阶段包含已测量的 Dev 优化，整合后需要重新基准测试，不能默认认为必然保留收益。

## 获准合并后的建议顺序

1. 保存当前 ACI-CN-Dev 提交，再引入 main 的独立启动、捕获、设置和 VR 改动。
2. 先统一 README 和配置，明确运行时设置的唯一来源。
3. 合并 PPU 节奏与 SPU reservation/event 更改。渲染改造之前先跑 reservation、MLAA 和帧节奏测试。
4. 采用 main 的渲染结构作为基础，逐项移植已验证的 Dev 修复。每组完成后都构建和测试。
5. 恢复性能和渲染文档及仍有效的回归测试。单独决定是否继续移除较旧的 P2P 测试。
6. 重新生成游戏源码、运行代码生成测试、构建 Release 并比对捕获。之后实测主菜单和飞行场景，再确认性能结论。

## 使用的命令

~~~powershell
git status --short --branch
git merge-base ACI-CN-Dev main
git log --reverse --oneline (git merge-base ACI-CN-Dev main)..main
git diff --name-status ACI-CN-Dev..main
git merge-tree --write-tree ACI-CN-Dev main
~~~
## 实际合并记录

分析完成后，获准将 `main` 的 `ed4c978` 合入 `ACI-CN-Dev` 的 `988f196`。上文记录的是合并前的判断，最终处理如下。

- 采用上游的 F4 设置、可选 VR、帧节奏补丁和渲染结构。沿用上游默认开启的半纹素偏移、树木点尺寸处理和热扰流修复。`RSX_TXLHALF` 与 `RSX_PSIZEMAX` 优先读取 `[RenderingFixes]`，缺项时兼容 `[Advanced]`。
- `vk_dres.inc` 和 `vk_xfer.inc` 使用上游的分层图像复制与回写路径。旧版传输代码引用了已移除的 `Surf.write_id` 和 `g_surface_write_id`。未移植依赖这些假设的 DRES 缓存，也未叠加旧版绘制状态和描述符缓存。
- 保留 Dev 的 SPU 调度选项、事件日志控制、MLAA 重试诊断、受哈希校验保护的 MLAA 特化及性能和渲染文档。采用上游的 P2P 监听描述符修复，并沿用上游对旧 P2P 测试的删除。
- `tools/generate.py` 在输出到独立目录时同步项目维护的构建文件、运行时源码和头文件，包括设置、VR、PPU、SPU 和联机模块。默认输出到 `gen/` 时跳过复制，避免同文件复制错误。

已重新生成游戏源码并构建 Release 版 `game.exe` 和 `rsxreplay.exe`。已核对构建目录中的受版本控制的运行时文件和 Release 示例配置。SPU 分派测试和 MLAA 三个循环的等价性测试通过。合并版的主菜单、F4、实飞画面、联机、VR 和帧时间仍需实测，历史性能数据仅供参考。
