# main v0.9.2 合并结果

本地提交 `d1b7466` 将上游 `ed4c978` 合入 `ACI-CN-Dev` 的 `988f196`。完整的合并前分析保存在该提交的同名文件中。

后续提交 `12345b7` 恢复了 P2P 测试，并增加了绘制绑定复用和描述符完整匹配。详见 [main-fix 合并记录](Main_Fix_Integration.zh-CN.md)。

## 首次合并的取舍

- 采用上游的 F4 设置、可选 VR、帧节奏补丁和渲染结构。沿用上游默认开启的半纹素偏移、树木点尺寸处理和热扰流修复。`RSX_TXLHALF` 与 `RSX_PSIZEMAX` 优先读取 `[RenderingFixes]`，缺项时兼容 `[Advanced]`。
- `vk_dres.inc` 和 `vk_xfer.inc` 使用上游的分层图像复制与回写路径。旧版传输代码引用了已移除的 `Surf.write_id` 和 `g_surface_write_id`。未移植依赖这些假设的 DRES 缓存，也未叠加旧版绘制状态和描述符缓存。
- 保留 Dev 的 SPU 调度选项、事件日志控制、MLAA 重试诊断、受哈希校验保护的 MLAA 特化及性能和渲染文档。采用上游的 P2P 监听描述符修复，并沿用上游对旧 P2P 测试的删除。
- `tools/generate.py` 在输出到独立目录时同步项目维护的构建文件、运行时源码和头文件，包括设置、VR、PPU、SPU 和联机模块。默认输出到 `gen/` 时跳过复制，避免同文件复制错误。

已重新生成游戏源码并构建 Release 版 `game.exe` 和 `rsxreplay.exe`。已核对构建目录中的受版本控制的运行时文件和 Release 示例配置。SPU 分派测试和 MLAA 三个循环的等价性测试通过。合并版的主菜单、F4、实飞画面、联机、VR 和帧时间仍需实测，历史性能数据仅供参考。
