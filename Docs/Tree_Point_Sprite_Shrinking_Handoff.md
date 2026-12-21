# 树木点精灵距离阈值缩小问题交接

## 当前目标

继续定位并修复树木纸片（billboard / point sprite）在距离跨过某个阈值后突然变小的问题。用户已更正现象：树木不是随着接近而连续缩小，而是在进入特定距离范围后才开始缩小。此前尝试的改动没有修复这个现象。

地形 mesh 与碰撞箱错位问题已由用户确认解决。相关半纹素偏移改动仍在工作区，排查树木时应保留。

## 项目和工作区

- 仓库：`E:\Games\Emulator\ACI-Reverse-Engineering\ACI-CN-Recomp`
- 分支：`ACI-CN-Dev`
- 当时 HEAD：`1f8dfd7 Add render scaling and TSS slot 15 support`
- HEAD 比 `origin/ACI-CN-Dev` 超前 1 个提交
- 这次交接只写文档，没有创建提交，也没有推送

交接时已有工作区修改：

- `config.example.ini`
- `rsx/vk_draw.c`
- `rsx/vp_spirv.c`
- `rsx/vp_spirv.h`
- 未跟踪：`VP_VULKANINFO_NVIDIA_GeForce_RTX_5070_Ti_Laptop_GPU_617_42_0_0.json`

不要覆盖或回退这些已有修改。除本交接文档外，排查过程产生的临时文件主要位于被忽略的 `Build/Temp`。

## 已有证据

### 绘制类型与着色器

- 对应绘制状态显示 `sprite=0x00020001`，顶点程序输出掩码包含点尺寸输出。这表明树木走点精灵路径。
- 相关顶点程序二进制是 `out/vpbr_3eb39732.bin`。
- 反汇编记录在 `Build/Temp/terrain-mesh-repro/terrain-vp.txt`。
- 程序在输出 `o[6].x` 写入点尺寸。着色器翻译器将该输出映射到 Vulkan 顶点输出的 PointSize。
- 反汇编第 52–61 条指令以点积、倒数平方根、倒数计算距离，并根据多个常量更新条件码。第 64–66 条指令包含条件分支，第 112 条执行 `MAX o[6].x, R1.x, c[466].y`。
- 点尺寸计算路径涉及倒数距离和常量缩放，并有最小值下限。静态反汇编中可见部分常量为 `c[465].y = 12`、`c[80].z = 10000`、`c[466].y = 0.125`。完整分支条件和实际输出仍需用正确的 RSX 条件码语义验证。
- 当前草稿解释器 `Build/Temp/point_eval.py` 尚未验证 RSX 条件码写入顺序、饱和操作与分支的全部语义。它得到的样例输出不能作为结论。

### Vulkan 点尺寸能力

设备能力档案 `VP_VULKANINFO_NVIDIA_GeForce_RTX_5070_Ti_Laptop_GPU_617_42_0_0.json` 报告：

- `largePoints = true`
- `pointSizeRange = [1, 2047.94]`

此前 `rsx/vk_present.c` 创建 Vulkan 设备时没有填写 `VkDeviceCreateInfo.pEnabledFeatures`，所以设备可选特性没有启用。Vulkan 规范要求使用大于 1.0 的点尺寸时启用 `largePoints`。树木顶点程序会写入点尺寸，缺少此特性可能造成光栅化结果不符合游戏期望。

已在 `rsx/vk_present.c` 查询 `VkPhysicalDeviceFeatures`，并在设备支持时启用 `largePoints`。同处新增启动日志，输出支持状态、启用状态、点尺寸范围和步进。运行时回放日志 `Build/Temp/large-points-replay/flight-before-capture.log` 已确认 RTX 5070 Ti Laptop GPU 报告 `supported=1 enabled=1 range=(1,2047.94) step=0.0625`。

已运行 `Build/Temp/build-game.cmd`，成功重建 `Build/Release/game.exe` 和 `Build/Release/rsxreplay.exe`。使用保存的 RSXCAP2 回放验证了 Vulkan 初始化、点精灵绘制以及启动诊断日志。可视回放里有飞行画面，但未包含用户报告的低空树木距离阈值场景，所以还不能确认树木缩小问题已被实机画面验证解决。

### 现有诊断代码

`rsx/vk_draw.c` 有一段临时 `RSX_POINTDBG` 日志，受高级配置项控制，最多输出 8 次点精灵绘制的信息，包括顶点程序、视口、常量和顶点属性。日志目标是标准错误输出。该选项没有加入 `config.example.ini`。

`point_params_en` 已由 RSX 状态解码器读取，但目前尚未找到它参与点精灵绘制行为的代码。

## 下一步排查

1. 用新建的 `Build/Release/game.exe` 进入用户报告问题的低空测试飞行，确认跨过同一距离阈值时树木尺寸是否恢复稳定。
2. 如果仍缩小，启用高级项 `RSX_POINTDBG=1` 并在阈值两侧各采集一组数据，重点比较顶点程序 `o[6].x`、距离输入、常量和 Vulkan 点尺寸状态。
3. 若点尺寸输出本身在阈值处跳变，再按 RSX 规范核对 `out/vpbr_3eb39732.bin` 中条件码更新、`ADDC_sat` 和 `BRI(LE.x)`。不要把未验证的 `Build/Temp/point_eval.py` 结果当作结论。
4. 视觉确认后移除临时 `RSX_POINTDBG` 日志，或保留为有明确用途的诊断选项。

## 重要边界

Vulkan 设备漏启用 `largePoints` 的代码缺陷已修复并经构建与回放启动日志验证。用户报告的低空树木距离阈值场景仍待窗口化游戏实测。已解决的地形半纹素偏移改动必须继续保留。

