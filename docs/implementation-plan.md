# InkBook (`inkbook`) 分阶段落地实施与质量评审计划

> **基线规范**：[`docs/design.md`](design.md)（v1.0 正式冻结版 / r4）  
> **协作模式**：主控会话（Supervisor）负责拆解派单、跨阶段依赖冻结、逐行代码审查、Sanitizer / Fuzz / 参考实现交叉验证与视觉走查；实现工作由独立 Worker Subagent 会话在严格隔离的目录/Worktree 下完成。

---

## 1. 阶段划分与并行拓扑

```mermaid
flowchart LR
    P1["Phase 1: libikb 核心 + port + CLI + 测试/Fuzz"]
    G1{"Gate 1: 主管代码审查<br/>ASan/UBSan + liblz4 互操作"}
    P2["Phase 2 (Worker A):<br/>libreader v1 + ikb-render + 排版测试"]
    P3["Phase 3 (Worker B, 并行):<br/>txt2ikb + epub2ikb + 转换确定性测试"]
    G23{"Gate 2 & 3: Worktree 合并<br/>真书转换 + MiSans 视觉走查"}
    P4["Phase 4: ikb-reader (SDL2) + README + 全链路验收"]
    G4{"Gate 4: 最终回归与发布提交"}

    P1 --> G1
    G1 --> P2
    G1 --> P3
    P2 --> G23
    P3 --> G23
    G23 --> P4
    P4 --> G4
```

- **为什么 Phase 1 先独立落地并冻结**：`libreader`（Phase 2）和 `txt2ikb`/`epub2ikb`（Phase 3）都直接依赖 `libs/ikb` 的二进制格式与 C 头文件契约。先把 Phase 1 做到 100% 过关并锁定头文件，Phase 2 与 Phase 3 就能在各自的 `git worktree` 中**零冲突并行开发**。

---

## 2. 各 Phase 交付范围、文件边界与主管验收门禁

### Phase 1：`libikb` 零依赖核心、平台适配、基础 CLI 与 Fuzz/单测

- **负责目录（独占）**：
  - 构建骨架：`CMakeLists.txt`（桌面 + `ESP_PLATFORM` 双模式，支持 `-DIKB_SANITIZE=ON` 与 `-DIKB_FUZZ=ON`）、`Kconfig`、`idf_component.yml`、`.gitignore`
  - 核心库：`libs/ikb/include/ikb/{ikb_types.h, ikb_codec.h, ikb_chapter.h, ikb_book.h}`、`libs/ikb/src/{ikb_internal.h, ikb_crc32.c, ikb_packbits.c, ikb_lz4.c, ikb_pixel.c, ikb_chapter.c, ikb_book.c}`
  - 平台层：`libs/ikb/port/{ikb_stdio.h, ikb_stdio.c}`（`FILE*` / 内存 `ikb_io_t` + POSIX `.tmp → fsync → rename → dir fsync` 原子发布 + inkbook 专属恢复扫描辅助）
  - CLI 工具：`tools/ikb_inspect.c`（含 `--verify` 全量校验与 `--extract <dir>` 导出正文及 `.pgm`/`.jpg`/`.png` 图片）、`tools/ikb_merge.c`（`--pack` 含 `--missing` / `--verify-all`，以及 `--split`）
  - 测试与 Fuzz：`tests/test_codec.c`、`tests/test_format.c`、`tests/fuzz/{fuzz_codec.c, fuzz_ikc.c, fuzz_ikb.c, fuzz_runner.c}`（兼容原生 libFuzzer 与 Apple Clang 独立变异语料运行器）、`tests/testdata/` 首批 golden `.ikc`/`.ikb` 样本
- **Supervisor Gate 1（主管必查项）**：
  1. **零外部依赖核查**：`libs/ikb/src/*.c` 仅 `#include` C11 标准头与自身头，严禁出现 `<stdio.h>`、`<stdlib.h>` 或第三方库；所有栈缓冲符合 `< 512 B` 约束。
  2. **严格编译**：`-std=c11 -Wall -Wextra -Werror -Wpedantic -Wshadow` 零警告。
  3. **LZ4 官方互操作验证**：若本机检出系统 `liblz4`（如 `/opt/homebrew/opt/lz4`），单测自动用官方 `LZ4_decompress_safe` 交叉解压 `ikb_lz4_encode` 的全部随机/边界块，验证块尾 5 字节/12 字节规则 100% 合规。
  4. **规范字节级核查**：逐项对照 `design.md` §3–§7 校验 Header 偏移、规范布局公式、`flags` 一致性、`TEXT_VERBATIM` 规则、`SOURCE_MISSING` / `HAS_MISSING_IMAGES`、缺章占位、流式零堆 `ikb_read_meta`/`ikb_read_toc`（含 UTF-8 安全截断 `truncated`）以及单遍 `O(n)` `ikb_verify_index`。
  5. **ASan + UBSan + Fuzz 压测**：开启 `-fsanitize=address,undefined` 跑通全部单测及数十万次确定性变异输入，零崩溃、零泄漏、零未对齐访问。

---

### Phase 2（并行 Worker A）：`libreader` v1 横排排版引擎、软光栅器与 `ikb-render`

- **工作隔离**：独立 Git Worktree（分支 `feat/phase2-reader`）
- **负责目录**：
  - `third_party/{stb_truetype.h, stb_image.h, stb_image_write.h}`
  - `libs/reader/include/reader/{rd_types.h, rd_source.h, rd_font.h, rd_layout.h, rd_render.h, rd_session.h}`
  - `libs/reader/src/{rd_internal.h, rd_utf8.c, rd_linebreak.c, rd_shape.c, rd_layout.c, rd_raster.c, rd_source_ikb.c, rd_session.c}`
  - `apps/reader/{font_builtin.c, font_ttf.c, image_stb.c, main_render.c}`（`ikb-render` 无头渲染输出 PGM/PNG + 耗时摘要）
  - `tests/test_reader.c` + `tests/testdata/` 期望渲染 PGM 基线
- **Supervisor Gate 2（主管必查项）**：
  1. `libs/reader/src/*.c` 同样满足纯 C11 零外部依赖（只依赖 `libs/ikb`），无浮点运算。
  2. `rd_shape_line()` 唯一性核查：确保测量、内置软光栅（`L8`/`I4`/`I1`）与 `on_glyph_run`/`on_image` 回调三方完全复用同一函数。
  3. 排版专项验收：中文双引号 `“”‘’` 与 `——`/`……` 避头尾、UAX #14 西文连字符与 `U+00AD` 软连字符、Bresenham 两端对齐（空格 `+0.5 em` 上限 + `0.35` 放弃阈值）、段末孤字 3 项守卫、标题 Keep-with-next、嵌套 `QUOTE` `max(arg)`、单行多张行内图、`DITHERED` 图缩放 box 滤波防摩尔纹。
  4. `TEXT_VERBATIM` 专项验收：`\n\n` 与仅含默认可忽略码点段落零高度、段中块级图拆分、默认可忽略码点零宽不画方框、UTF-16 偏移换算精确匹配、连续调字号 N 次再恢复原字号页首零漂移。
  5. **主管多模态视觉走查**：使用真实中文字体（如 `MiSans-Regular.ttf`）调用 `ikb-render` 渲染综合图文页为 PNG，由主管直接查看渲染图像，检查基线、字距、标点、插图灰阶与装饰线视觉质量。

---

### Phase 3（并行 Worker B）：纯 C 转换工具链（`txt2ikb` & `epub2ikb`）

- **工作隔离**：独立 Git Worktree（分支 `feat/phase3-converters`）
- **负责目录**：
  - `third_party/{miniz.c, miniz.h, stb_image_resize2.h}`
  - `tools/txt2ikb.c`（零依赖 TXT 切章、段落空行折叠、默认 `512 KiB` 段落边界自动拆章、`SOURCE_DATE_EPOCH` / `--timestamp`、LZ4 压缩输出 `.ikb`）
  - `tools/epub2ikb.c`（EPUB OPF/NCX/NAV 目录解析 + 自研轻量流式 XHTML 状态机提取 `Spans`/`Footnotes`/`Images` + `U+FFFC`/`U+2028` 映射 + `stb_image`/`stb_image_resize2` 下采样转 `I4` + 可选 `--dither none|bayer|fs` + `min(LZ4_RAW, PACKBITS, RAW)` 择优写出 `.ikb`）
  - `tests/test_converters.c`（合成 TXT 与真实结构迷你 EPUB 转换测试、两次转换逐字节确定性对比、`ikb-inspect --verify` 全量校验）
- **Supervisor Gate 3（主管必查项）**：
  1. `txt2ikb` 确认零 `third_party/` 依赖；`epub2ikb` 流式 XHTML 解析面对畸形标签/实体/缺图不崩溃、无内存泄漏（ASan+UBSan）。
  2. 确定性测试：相同输入两次运行输出 SHA-256 100% 一致，且 100% 通过 `ikb-inspect --verify`。
  3. 与 Phase 2 合并联调：将 `epub2ikb` 和 `txt2ikb` 产出的 `.ikb` 直接喂给 `ikb-render` 渲染出图并做视觉走查。

---

### Phase 4：SDL2 桌面仿真阅读器 `ikb-reader`、文档收口与全链路验收

- **负责目录**：
  - `apps/reader/main_sdl.c`（默认 `684×1216` 视口、`--scale`、左右翻页/跨章、`T` 目录、`+/-` 动态字号重排、`I` 插图模式、`N` 脚注弹层、`B` `L8/I4/I1` 预览切换、`G` 调试框与耗时 HUD；`find_package(SDL2 QUIET)` 自动探测，同时提供无 SDL2 环境下的编译期语法/接口桩校验测试）
  - 仓库顶层 `README.md`（快速开始、构建选项、CLI 用法、ESP-IDF 集成说明、架构索引）
- **Supervisor Gate 4（最终发布门禁）**：
  1. 全量 `cmake` + `ctest`（常规构建与 `-fsanitize=address,undefined` 构建双绿）。
  2. 模拟 ESP-IDF 组件源文件清单独立编译验证（确保 `libs/ikb/src` + `libs/reader/src` 在严格 `-std=c11 -Wall -Wextra -Werror -Wpedantic` 下无任何宿主头文件泄漏）。
  3. 全链路端到端实测（TXT/EPUB → `.ikb` → `--split` `.ikc` → `--pack` `.ikb` → `--verify` → `--extract` → `ikb-render` PNG 视觉检查）通过后推送 `main`。

---

## 3. 主管调度与质量控制规程

1. **派单契约**：每个 Worker 启动时拿到明确的「只读规范 + 独占文件清单 + 禁止越界修改清单 + 本地必过自检命令」；Worker **只改代码与跑测试，不执行 `git push`**。
2. **独立复验**：Worker 汇报完成后，主管必须在主会话亲自运行 `git diff` 逐文件审查，并独立重跑 ASan+UBSan 测试与边界抽查。
3. **打回返工**：若发现任何未对齐规范、潜在溢出、内存泄漏或视觉瑕疵，主管通过 `send_message` 将具体行号与复现用例发回原 Worker 会话修复，直至完全通过 Gate 后再由主管统一 `commit & push`。
