# InkBook × WeRead / 嵌入式固件集成指南

本文档记录 `inkbook`（`.ikb` / `.ikc`、`libikb`、`libreader`）与外部在线阅读协议库 **`libweread`** 及嵌入式墨水屏固件 **`weread-firmware`**（目标硬件：Metalio 470 / ESP32-S31、684×1216 墨水屏 + SD 卡 FatFS）的集成方案、迁移路径与实机验收计划。

`inkbook` 主规范 [`docs/design.md`](design.md) 保持 100% 协议中立；所有与 WeRead、`.wrz`、云端进度同步及特定硬件相关的约定均集中于本文档。

---

## 1. 集成目标：统一章节缓存与本地书库

当前 `weread-firmware` 中存在三条并行的书籍/章节存储格式：

| 现有格式 | 现状痛点 | 迁移至 InkBook 后的替代方案 |
|---|---|---|
| `.wrc`（ZIP32 STORE 单章图文） | 开章反复扫 ZIP + 解析 XHTML + 一次性解码全章彩色 JPEG/PNG，耗时与 PSRAM 峰值高 | **`.ikc`（`IKC1`）**：单次顺序读前半段，开章零读图、按页懒解码 |
| `.wrt`（`WRT1` 纯文本快照） | 丢弃标题层级、脚注、插图和行内小图，与 `.wrc` 双份共存占空间 | **废弃 `.wrt` / `.wrc` 双轨**，统一由单一 `.ikc` 替代 |
| `.wrz`（`WRZ1` 原始加密包） | 适合联网快存、保留加密出版书原始响应 | **保留不变**：作为联网落盘层，阅读或批量离线时惰性展开为 `.ikc` |
| 本地 `.epub` / `.txt` / `.ebook` | 设备端解析 EPUB 较重；`.ebook` 缺富文本语义与 4-bit 灰度 | 本地书库原生支持 **`.ikb`（`IKB1`）**，PC 端通过 `epub2ikb`/`txt2ikb` 预转换 |

---

## 2. 阶段 A：`.wrz → .ikc` 离线惰性展开与零转码导出 `.ikb`

### 2.1 存储布局衔接

沿用 `libweread` v2 目录布局（`books/<book_dir>/v<version>/chapters/<uid/256>/`）：

- 联网下载/批量离线仍写入 `<uid>.wrz`（TXT 书 `<uid>t.wrz`），同时在 `tar` URL 有效期内预热章节图片到 `cache/img/`；
- 阅读打开章节时的本地查找优先级演进为：
  `book.ikb` → `book.epub`（兼容旧归档）→ `<uid>.ikc` → `<uid>.wrz`（离线惰性展开为 `<uid>.ikc`）→ 联网拉取 `.wrz` 并展开；
- 展开 `<uid>.ikc` 时：
  - `IKC1.chapter_uid` = WeRead `chapter_uid`；
  - `IKC1.flags` 置 `TEXT_VERBATIM`（见 §3）；
  - `IKC1.text_codec` 默认用 `IKB_CODEC_RAW`（免去板端 LZ4 哈希表压缩开销，开章零拷贝）；
  - 插图走 **JPEG/PNG 直通**（`pixel_fmt = IKB_PIX_JPEG | IKB_PIX_PNG`, `codec = IKB_CODEC_RAW`），通过 `wr_image_probe_size()`（JPEG SOF / PNG IHDR）探测尺寸写入 `enc_w`/`enc_h`/`orig_w`/`orig_h`；缺失图片写 `IKB_PIX_NONE`（保留 `alt` 描述）。

### 2.2 FatFS 适配器与开机恢复

`weread-firmware` 在宿主侧提供：

1. **带互斥锁的 `ikb_io_t` FatFS 适配器**：封装 `f_lseek + f_read` 为原子的 `read_at`，满足 `libikb` 无状态并发切片访问契约（`design.md` §7.1）；
2. **PSRAM 分配器 `ikb_alloc_t`**：`alloc` 映射至 `heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)`，对 `ikb_limits_t` 设定板端安全预算（建议 `max_text_bytes = 512 KiB`、`max_image_raw_bytes = 2 MiB`、`max_spans = 65536`）；
3. **`.tmp` + `.bak` 原子发布与开机恢复**：严格按 `design.md` §6.3 执行，集成进固件 SD 挂载后的书库自检流程。

### 2.3 已缓存 `.ikc` 零转码合并为 `.ikb`

在离线管理面板中，用户可以将某本书当前已缓存的 `.ikc` 一键合并为 `book.ikb`（或导出到 SD 卡可读目录）：

- 通过 `ikb_merge_begin()` 写入 `IKB_META_TITLE`、`IKB_META_AUTHOR`、`IKB_META_BOOK_ID`（WeRead `bookId`）、`IKB_META_SOURCE_VER`（WeRead `version`）、封面与目录 TOC；
- 按目录顺序遍历：本地存在 `<uid>.ikc` 则调用 `ikb_merge_add_ikc()`（4 KiB 恒定缓冲纯字节拷贝，零转码）；未下载或需购买章节调用 `ikb_merge_add_missing(uid, 0)` 写入缺章占位，保持 TOC 下标与全书章节结构不漂移。

---

## 3. WeRead 云端 UTF-16 进度同步与 `TEXT_VERBATIM`

WeRead 服务端通过 `/book/read` 接口以 **UTF-16 码元偏移**同步章内阅读位置。

1. **写入规则**：从 `.wrz` 展开 `.ikc` 时必须置位 `IKC1.flags` 的 `TEXT_VERBATIM`（bit4）：在满足 `design.md` §3.1 控制字符清洗前提下，不随意删除正文空白或零宽字符，仅在插图位置插入 `U+FFFC` 并将 `<br/>` 映射为 `U+2028`。
2. **偏移换算**：在 `TEXT_VERBATIM` 下，本地 UTF-8 字节位置 `p` 换算为 WeRead 云端 UTF-16 偏移的基准公式（`design.md` §4.5）：

   $$\text{weread\_utf16}(p) = \text{utf16}(p) - \left|\{\, i : \text{Images}[i].\text{text\_offset} < p \,\}\right|$$

   脚注采用旁路锚点存放，不向 `Text` 注入 `[注N]` 字面串，避免了旧版 `RichCollector` 拼接 `[注1]` 带来的额外偏移误差。
3. **M4 实测核对项（待决）**：现有 `weread-firmware/main/business/weread/weread_reading.cc` 已验证纯文本章的 UTF-16 换算（`\n` 计 1、图片不计入）。M4 上板联调时，需选取含多级标题、`<br/>` 软换行、块级插图、行内小图（`s-pic`）和脚注的真实微信读书出版书，与手机端微信读书双向同步实测核对，确认服务端对换行与插图的具体计数口径。

---

## 4. JPEG/PNG 直通解码与可选后台转码策略

### 4.1 宿主解码器注入

`.wrz → .ikc` 阶段采用 JPEG/PNG 直通时，`libikb` 的 `ikc_decode_image()` 返回 `IKB_ERR_UNSUPPORTED`，由 `libreader` 调度宿主注入的 `rd_image_decoder_t`（`design.md` §8.4）：

- 固件侧实现 `rd_image_decoder_t::decode`，内部直接复用现有 `DecodeImageToL8(blob, blob_len, want_w, want_h, ...)`（已支持渐进式 JPEG 与流式降采样）；
- 相比旧 `.wrc` 流程（开章阶段一次性解码最多 32 张图），新流程把解码推迟到**实际翻到含图页时单张触发**，并由 `rd_session` 的 2–4 张图片 LRU 兜底相邻翻页。

### 4.2 可选后台转码（JPEG/PNG → `I4`）

- **默认策略：关闭**。先在 M4 实测单页按需解码 JPEG 的翻页延迟——若单张解码配合 `PreRenderWorker` 后台预渲染已能做到翻页无感，则无需引入额外的 SD 卡写入磨损。
- **可选开关（仅在实测确有收益时开启）**：仅当设备处于**充电且前台空闲**时，后台低优先级任务将直通 `.ikc` 中的 JPEG/PNG 解码缩放至正文宽（如 `612 px`）并量化为 `I4 + LZ4_RAW`，生成新 `.ikc` 并通过 `.tmp/.bak` 原子替换原文件。因单章完全自包含，随时可中断且不影响其他章节。

---

## 5. 阶段 B & C：本地书库 `.ikb` 与 `libreader` 收敛

### 5.1 阶段 B：本地书库原生支持 `.ikb`

- 固件本地书库扫描器新增识别 `.ikb` 扩展名（**严格忽略 `.ikc`**，避免把缓存碎片误扫为独立书籍）；
- 书架列表与详情页通过 `ikb_open()` + `ikb_read_meta()` + `ikb_decode_cover()` 单次 `fseek` 获取书名、作者与 `I4` 封面，零目录/正文 I/O；
- PC 端推荐用户使用 `epub2ikb` / `txt2ikb` 预转换为 `.ikb`（预烘焙 `I4 + LZ4_RAW` 插图）再传书。

### 5.2 阶段 C：统一排版与软光栅管线

- **内容源适配**：为微信读书实现轻量的 `rd_source_weread`（实现 `rd_source_t` 的 4 个回调），缺章返回 `IKB_ERR_NOT_FOUND` 并通知异步下载任务；
- **字体适配**：将内置 25/30 px 点阵字库、SD 卡 `.ef` 与 TTF 封装为统一的 `rd_font_t` / `rd_face_t`（利用 `rd_face_t::prewarm` 对接现有 TTF 预热逻辑）；
- **帧缓冲直出**：`rd_raster_page()` 直接输出 `I4`（`684×1216` 约 406 KiB）或 `I1`（约 102 KiB）帧缓冲至 EPD 驱动，并利用 `rd_page_info_t.refresh_hint`（`RD_REFRESH_FAST` / `RD_REFRESH_GC16`）驱动波形选择。

---

## 6. M4 实机验收与压测清单（Metalio 470 / ESP32-S31）

| 验收项 | 方法 | 通过标准 |
|---|---|---|
| **开章与翻页性能对比** | 用 `WeReadPerf` 对比同一本图文书（含 ≥ 10 张插图）在 `.wrc`、直通 `.ikc`、预烘焙 `I4` `.ikb` 下的 `read / img / layout / raster` 耗时 | `.ikc` 开章 `img` 降至仅当前页耗时（首页无图时 = 0 ms）；预烘焙 `.ikb` 含图页 `img` 耗时大幅低于 JPEG 软件解码 |
| **实测数据回填** | 采集 15 KiB / 30 KiB 正文 LZ4 解压、120 KiB `I4` 图解压、`684×1216 I4` 光栅化及 FatFS 读取真实耗时 | 用实测值替换 `design.md` §3.3、§8.4、§10.1 中的全部估算值 |
| **堆栈余量** | 记录任务 `stack_free`、`heap_internal` 与 `largest_psram` | 单章解析与排版无栈溢出，连续翻页 200 页无内存泄漏 |
| **云端进度核对** | 含标题/软换行/插图/脚注的真书在 470 与手机微信读书间双向同步 | UTF-16 偏移完全吻合或据此修正换算细节 |
| **掉电注入恢复** | 在 `.ikc` 写盘与 `.ikb` 合并的 `.tmp`/`.bak` 各阶段模拟断电重启 | 开机恢复后书库无半截文件，旧副本可回滚或完好 `.tmp` 可正确发布 |
