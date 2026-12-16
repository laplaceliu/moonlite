# 月织 · 镜渊回响 / LUNAR LOOM: Echoes of the Mirror Abyss

> 以光为线，缝合失落的倒影；在月蚀吞没群星之前，把镜渊重新织回天穹。

基于 **MoonLite Engine**（C++23 · WebGPU / WASM · Clustered Forward+ PBR）制作的浏览器端 3D 动作解谜作品集游戏。
一次完整的“织光闭环”体验：**3 章战役 · 185 格镜面晶格 · 连织 Combo · 星移 / 灵爆 · 蚀月君主 Boss · 评级 S/A/B/C**。

![Title](screenshots/title.png)
![Gameplay](screenshots/gameplay_loop.png)
![Pulse](screenshots/pulse.png)

---

## 1. 玩法设计

你是一缕从月蚀中诞生的「织光者」。

- **织线**：按住鼠标左键，光蛾经过的镜面晶格会留下一段光带（消耗织线能量）。
- **闭环**：松开左键收线，或让光带回到已经走过的格子——闭合回路内及边界上的所有镜面都会被**净化**并计分。
- **连织 Combo**：连续织出闭环不断连，Combo 越高得分倍率越高。
- **守心**：蚀影会追逐你、碰触你并**撕断光带**。已净化的镜面会灼烧并减速它们。
- **织线能量**：初始 160，每枚节点消耗 3.4，停手后自动回复；连续长线要留意余量。

### 操作

| 输入 | 动作 |
| --- | --- |
| `WASD` / 方向键 | 移动光蛾（惯性平滑） |
| 按住鼠标左键 | 开始织线；松开收线 |
| `Space` | **星移 Dash**（0.18s 高速冲刺 + 短暂无敌，冷却 1.0s） |
| 鼠标右键 | **灵爆 Pulse**（7.6m 范围震退、眩晕并灼烧蚀影，短暂无敌，冷却 2.3s） |
| `Esc` / `P` | 暂停 / 继续 |
| `M` | 静音切换 |
| `R` | 结算界面重新挑战 |

### 三章战役

| 章节 | 月相 | 净化目标 | 星门 | 同屏蚀影 | 刷怪间隔 | 特殊机制 |
| --- | --- | --- | --- | --- | --- | --- |
| 第一章 | 弦月 CRESCENT | 40% | 2 | 3 | 5.8s | 教学节奏，Wisp 引路 |
| 第二章 | 望月 GIBBOUS | 55% | 3 | 5 | 4.6s | Lancer 预判冲刺，节奏加快 |
| 第三章 | 月蚀 ECLIPSE | 70% | 3 | 7 | 3.7s | **蚀月君主**登场，持续侵蚀已净化镜面 |

### 蚀影图鉴

- **Wisp 游影**：基础追击者，两侧带环绕伴星。
- **Lancer 掠影**：会蓄力突进，预判你的走位。
- **Shade 蚀影**：高速纠缠，切断光带半径更大。
- **Eclipse Sovereign 蚀月君主**：第三章 Boss，12 片双交错环构成的暗月；定期侵蚀已净化的镜面，织出大环将它一并封印。

### 结算评级

Victory 后按 `HP + 最大连击 + 用时 + 受击次数` 综合评定 **S / A / B / C**，HTML 结算卡展示分数、最高连击、用时、净化格数、闭环数、受击次数，并在 `localStorage` 记录最佳织绩。

---

## 2. 视听与技术美术

### 美术方向：黑曜石观星台 × 流光晶格

- **纯主立方体实例化美术**：整个场景不使用外部模型文件，全部由引擎的主网格立方体实例拼装——分层黑曜石平台、三圈虚线符环（56 / 40 / 28 节）、四角符文柱与棱晶、双门塔、方尖碑、远景独石碑、37+ 颗浑天弧珠、侧翼漂浮晶片、185 块镜面砖（底砖 + 45° 嵌片）、16 片玩家星盘环、Rift 星门 8 片光环、Boss 12 片交错环、12 个对象池冲击环。
- **自定义全屏 WGSL 日蚀星空背景 Pass**：直接替换 HDR 背景填充——三层星野（62 / 118 / 236 阈值星点）、星云、极光带、山脊剪影、暗月盘 + 铜色月缘 + 高斯日冕 + 双层 halo + 暖色地平线闪光。
- **PBR 光照与后处理**：Clustered Forward+、4 级 CSM 阴影、IBL、SSR 湿镜面反射、Bloom、GTAO、FXAA、自适应分辨率。
- **GPU 计算粒子**：闭环净化金浪、星光爆发、冲击环、环境浮尘、受伤红晕与低血边缘提示。
- **HDR 调色**：深靛蓝夜空 / 月象牙金 / 欧泊青 / 暗影品红；净化后的镜面为暖金沙色并带金青嵌片自发光。
- **UI**：HTML/CSS 容器查询（`cqw`/`cqh`）标题页、三律卡、暂停/结算/失败浮层与工具条；游戏内 HUD 使用嵌入子集 TTF 在引擎 UI Pass 中渲染（全中文 + 英文 + 数字，顶部锚定对齐）。
- **音频（零采样）**：`lunar_audio.js` 使用 Web Audio API 实时生成——Dm9 / Bbmaj7 / Gm9 / A7sus4 生成式 pad、五声音阶拨弦琶音、延迟与卷积混响，随章节强度动态变化；18 种程序化 SFX（织线/闭环/断线/灵爆/星移/受击/星门/君主等）。

---

## 3. 技术亮点

- **零外部资源依赖**：模型 = 主立方体实例；字体 = 73KB 嵌入子集 TTF；音频 = 纯 Web Audio 程序化合成。
- **极轻发布体积**：Release WASM（`wasm-opt -O3 --strip-debug`）约 **1.03 MB**，JS glue 约 **121 KB**，HTML+音频脚本约 **50 KB**。
- **高帧率**：实机 1280×720 下稳定 **60 FPS**，每帧仅 **37–61 draw calls**（GPU 视锥/Hi-Z 剔除 + 实例化主网格）。
- **工程结构**：`lunar_loom_setup.cpp`（场景/实体/JS 桥接）、`lunar_loom_play.cpp`（规则/输入/敌人/自动机/无头自测）、`lunar_loom_visuals.cpp`（逐帧动画/光照/相机）、`lunar_loom_hud.cpp`（HUD/主循环）、`lunar_sky.cpp`（WGSL 星空背景）、`main.cpp`（WebGPU/WASM 宿主与无头入口）。
- **自动化验证**：`run_headless_selftest()` 内置自动织光机器人，在 Node 无头环境跑完整三章；`tools/smoke_probe.cjs` 使用 Playwright + Chromium Vulkan/WebGPU 做真实浏览器冒烟测试。

### 随游戏修复/增强的引擎能力

| 文件 | 变更 |
| --- | --- |
| `engine/rhi_webgpu/src/rhi_device.cpp` | 深度比较统一 `LessEqual`（修复 depth prepass 后 Forward+ PBR 严格 `Less` 导致几何体整体不可见的驱动兼容问题）；无设备时同一 mip 纹理上传覆盖最近一次 pending write，避免动态图集导致主机内存累积；**软件光栅适配器识别（SwiftShader / llvmpipe / WARP 等）+ 软件交换链缩放（0.5x）** |
| `engine/render/src/forward_plus.cpp` / `forward_plus.hpp` | 新增 `HdrBackgroundCallback`（PBR Pass 前填充并清屏 HDR 背景）；新增 `set_gpu_culling_enabled()` 开关（关闭时填 identity 索引并直接绘制）；UI 字体图集仅在新增字形时标脏，避免每帧重复上传；**软件回退档：关闭阴影/IBL/点光源簇/GPU 剔除/Hi-Z/GTAO/Bloom/SSR/TAA/FXAA，使用 lite PBR 与 lite PostFX 管线，PBR 直写深度跳过深度预通道，CPU 视锥剔除 + 不透明实例前到后排序 + 透明实例合批，输出 `output_width/output_height` 修复低分辨率档 UI 布局** |
| `engine/rhi_webgpu/src/rhi_device.cpp` / `engine/runtime/src/engine.cpp` | **整帧单命令缓冲批处理**：`begin_command_batch()/end_command_batch()` 把渲染/计算 Pass 与纹理拷贝录进同一个 `CommandEncoder`，每帧仅一次 `queueSubmit` |
| `engine/render/shaders/pbr_forward_lite.slang`、`post_fx_lite` | 面向 CPU 软件光栅器的极简 PBR（半球环境光 + Lambert + 金属天光 sheen + 自发光）与 ACES 轻量 Tonemap，避免软件 JIT 在大着色器分支/寄存器压力上退化 |
| `engine/render/shaders/gpu_terrain_lite.slang`、`gpu_water_lite.slang` | 软件档户外地形/水体轻量着色器（保留高度位移与岸线深浅吸收，去掉体积云/焦散/尾迹循环等重负载） |
| `engine/render/src/gpu_compute_systems.cpp` | 软件档粒子/虫群/弹幕容量上限（64/96/128）；粒子改为 CPU 积分 + 单次小上传，省去软件光栅器上的 compute dispatch |
| `engine/render/shaders/ui_overlay.slang` / `font_atlas.*` / `forward_plus.cpp` / `engine/runtime/src/engine.cpp` | 纯色面板跳过字体图集采样；`queue_ui_text` 的 TTF 路径统一为顶部锚定（内部加 ascent）并新增 `FontAtlas::ascent()`；WASM 嵌入式 12KB ASCII 子集字体替代占位方块字形；`UiContext` 改用逻辑输出尺寸定位；`load_ui_font_system` 默认 14px 提升面板行距 |
| `engine/platform/src/platform_host.cpp` | Web 输入钩子增加按键/鼠标按下锁存（`latch`）与 `blur` 清理，修复快速点击/短按在帧间丢失（Space/F/Q/E/Tab/F1/B、左右键） |

### 性能剖析与软件 WebGPU 回退（Profiling）

在 Linux + Edge 默认配置下，WebGPU 适配器为 **Google SwiftShader（CPU 软件光栅）**，GPU 进程占用 ~10 核、渲染进程仅 ~5%，原版三个 samples 只有 **1.2–2.6 FPS**（单帧 380–810 ms）。通过 adapter info 日志、进程 CPU 采样与逐 Pass 开关矩阵定位到瓶颈：

- 全量 PBR/后处理/阴影/体积云在 CPU 光栅上不可承受；
- 大着色器即使关闭所有特效分支，软件 JIT 的寄存器压力仍让 720p `post_fx` 单 Pass 耗 ~70 ms；
- 逐 Pass 独立 `queueSubmit`、GPU compute 粒子/虫群在 SwiftShader 上开销高；
- 缺少 UI 字体与逻辑输出尺寸错位导致 HUD 方块字/错位。

优化后在同一 Edge SwiftShader 环境（真实显示 1280×720）三个 showcase 均稳定 **60 FPS**：

| 样例 | 优化前（Edge/SwiftShader） | 优化后（Edge/SwiftShader） | 硬件 Vulkan（RTX 4080） |
| --- | --- | --- | --- |
| Lunar Loom | 1.2 FPS | **60 FPS**（max 16.8 ms） | 60 FPS（全画质） |
| Core Breach | 2.6 FPS | **60 FPS**（max 16.8 ms） | 60 FPS（全画质） |
| Windborne Isle | 2.2 FPS | **60 FPS**（max 16.8 ms） | 60 FPS（全画质） |

> 硬件 GPU / 原生 `wgpu-native` 路径保持完整画质（1.0 分辨率、4 级 CSM、SSR/Bloom/GTAO/FXAA、体积云、全量粒子）。在 Linux 上想强制 Edge/Chrome 使用硬件 WebGPU，可附加启动参数 `--enable-features=Vulkan --use-angle=vulkan --enable-unsafe-webgpu`。

---

## 4. 构建与运行

### 直接运行发布包

发布产物位于仓库根目录 `dist/lunar_loom/`（`index.html`、`lunar_audio.js`、`moonlite_lunar_loom.js`、`moonlite_lunar_loom.wasm`、`FONT_LICENSE.txt`）。
WebGPU 需要安全上下文，通过本地 HTTP 服务打开即可：

```bash
cd dist/lunar_loom
python3 -m http.server 8787
# 使用新版 Chrome / Edge 访问 http://127.0.0.1:8787/
```

> 推荐使用开启 WebGPU 的 Chrome / Edge（桌面独显或现代核显）；不支持时会显示引导提示。

### 从源码构建 WASM

```bash
source "${EMSDK:-$HOME/.local/emsdk}/emsdk_env.sh"
bash samples/lunar_loom/tools/configure_wasm.sh
cmake --build build-lunar-loom-wasm --target moonlite_lunar_loom -j
# 产物：build-lunar-loom-wasm/samples/{index.html,lunar_audio.js,moonlite_lunar_loom.js,moonlite_lunar_loom.wasm}
```

可选环境变量：

- `MOONLITE_LUNAR_LTO=ON`：启用 LTO（更小更快，构建更久）。
- `MOONLITE_LUNAR_LOOM_DEBUG=ON`：追加 `-sASSERTIONS=2 -sSTACK_OVERFLOW_CHECK=2 -g` 便于调试。
- `MOONLITE_LUNAR_LOOM_DEBUG=OFF`（默认）：执行 `wasm-opt -O3 --strip-debug`。

### 无头自测

```bash
node build-lunar-loom-wasm/samples/moonlite_lunar_loom.js
# [LunarLoom] SELFTEST phase=4 round=3 victory=1 score=34845 tiles=330 loops=9 enemies=39 maxCombo=4 hits=0 time=53.5s rank=S
```

### 浏览器冒烟测试（可选）

```bash
# 需安装 Playwright + Chromium，并在桌面/虚拟显示下使用真实 GPU WebGPU
(cd dist/lunar_loom && python3 -m http.server 8787 &)
PLAYWRIGHT_PATH=/path/to/playwright xvfb-run -a node samples/lunar_loom/tools/smoke_probe.cjs
```

脚本会自动验证：WebGPU 就绪 → 点击开始 → WASD 闭合一次净化 → 右键灵爆 → 空格星移 → Esc 暂停/恢复 → 静音切换，并检查全程无控制台错误、无 4xx/5xx 请求，截图输出到 `/tmp/lunar_*.png`。

### 其他工具

- `tools/configure_wasm.sh` — Emscripten + Ninja 配置脚本（复用 `build-studio-wasm/_deps` 的源码缓存）。
- `tools/subset_font.py` — 由文泉驿正黑重新生成 HUD 子集字体（`--text-file` 可追加字符；需要 `fonttools`）。
- `tools/smoke_probe.cjs` — 上述 Playwright 冒烟脚本。

---

## 5. 验证记录

| 项目 | 结果 |
| --- | --- |
| Node WASM 无头自测 | `phase=4 round=3 victory=1 score=34845 tiles=330 loops=9 enemies=39 maxCombo=4 hits=0 time=53.5s rank=S` |
| 浏览器 Release 冒烟 | `织机就绪 · WEBGPU 已连接`；`LunarAudio.ready=true`；暂停/恢复、静音切换均正常；控制台错误 0、失败请求 0 |
| 实机帧率 / 绘制（硬件 Vulkan WebGPU） | 1280×720、NVIDIA Vulkan WebGPU：三个 samples 均 60 FPS，Lunar Loom 37–61 draws |
| 实机帧率（Edge 默认 SwiftShader 软件 WebGPU） | 1280×720：Lunar Loom / Core Breach / Windborne Isle 均 **60 FPS**（p95 16.8 ms） |
| 发布包体积 | `moonlite_lunar_loom.wasm` ≈ 1.03 MB，`moonlite_lunar_loom.js` ≈ 121 KB，其余 ≈ 50 KB |
| 原生回归测试 | `moonlite_editor_core_tests`、`moonlite_forge_daemon_tests` 通过；`moonlite_unit_tests` 仅 2 项 `gpu_executed` 检查失败（本机无原生 `wgpu-native` 动态库，需真实 GPU 设备，与本次改动无关） |

---

## 6. 目录结构

```
samples/lunar_loom/
├── index.html                 标题/暂停/结算 HTML 覆盖层、CSS 容器查询 UI、JS 协议
├── lunar_audio.js             程序化 Web Audio 配乐 + 18 种 SFX
├── main.cpp                   WASM/WebGPU 宿主、帧循环、Node 无头自测入口
├── lunar_loom_game.hpp        游戏状态、实体池、数据结构与接口
├── lunar_loom_internal.hpp    网格/能量/速度常量与调色板
├── lunar_loom_setup.cpp       场景搭建、字体加载、实体与 JS 桥接
├── lunar_loom_play.cpp        规则、输入、敌人 AI、闭环判定、自动玩家、自测
├── lunar_loom_visuals.cpp     逐帧动画、光照/材质、相机、回合配置、评级
├── lunar_loom_hud.cpp         HUD 绘制与主循环
├── lunar_sky.cpp / .hpp       全屏 WGSL 日蚀星空背景 Pass
├── assets/
│   ├── LunarLoomSans.ttf      文泉驿正黑子集（73KB）
│   ├── lunar_loom_font.hpp    自动生成的字体字节数组
│   └── FONT_LICENSE.txt       字体来源与许可证（GPL-2 with font embedding exception + M+ FONTS License）
├── screenshots/               Release 实机截图
└── tools/                     WASM 配置、字体子集化、Playwright 冒烟脚本
```

## 7. 字体许可

内嵌 HUD 字体为 **WenQuanYi Zen Hei（文泉驿正黑）** 的字符子集，遵循 GPL-2 with Font embedding exception 与 M+ FONTS License；完整说明见 [`assets/FONT_LICENSE.txt`](assets/FONT_LICENSE.txt)。
