# `design.md` 二轮设计评审意见（r2 → r3）

| 项目 | 内容 |
|---|---|
| 评审对象 | [`docs/design.md`](design.md)，提交 `0b1134e`（v1.0 草案 **r2**） |
| 评审日期 | 2026-12-29 |
| 评审范围 | r2 新增/修订的格式不变量（§3–§6）、`libikb` C11 API（§7）、`libreader` 细节边界（§8）及开源规范中立性（全文） |
| 处理结果 | 全部意见已在 **r3** 修订中解决，WeRead 专有集成内容拆出至 [`docs/integration-weread.md`](integration-weread.md) |

> 文中 `Lxxx` 行号均指 r2（`0b1134e`）中 `docs/design.md` 的行号。

---

## 0. 总评

r2 对 r1 的修订非常扎实：补齐了 `U+FFFC` 插图占位、`U+2028` 软换行 + `u32 span_count`、`enc_w/enc_h` 强制非零、`rd_image_decoder_t`、`DITHERED` 缩放防摩尔纹、完整中文引号避头尾、`rd_font_t / rd_face_t` 分层、无状态 `read_at`、`on_glyph_run` + 共用 `rd_shape_line`、缺章占位及 FatFS `.tmp/.bak` 恢复机制。

按实现级视角对 r2 逐行核查后，发现 **14 处遗留或由 r2 修订引入的矛盾与缺口**（含 3 处阻塞 M1 实现的规范冲突/API 回归），修正后即可作为 v1.0 冻结候选版进入 M1 编码。

### 0.1 r2 重排字段复核

已逐字节复核 r2 重排后的 64 B `IKC1` Header（`0x00..0x3F`）：

| 偏移 | 长度 | 字段 | 对齐核对 |
|---:|---:|---|---|
| `0x22` | 2 | `footnote_count` (`u16`) | 2 B 对齐，正确 |
| `0x24` | 2 | `image_count` (`u16`) | 2 B 对齐，正确 |
| `0x26` | 2 | `reserved1` (`u16`) | 2 B 对齐，正确 |
| `0x28` | 4 | `span_count` (`u32`) | 4 B 对齐，正确 |
| `0x2C` | 4 | `str_pool_offset` (`u32`) | 4 B 对齐，正确 |
| `0x30` | 4 | `str_pool_size` (`u32`) | 4 B 对齐，正确 |
| `0x34` | 4 | `char_count_utf16` (`u32`) | 4 B 对齐，正确 |
| `0x38` | 4 | `header_crc32` (`u32`) | 覆盖 `0x00..0x38` 共 56 B，正确 |
| `0x3C` | 4 | `meta_text_crc32` (`u32`) | 4 B 对齐，总长 64 B，无空洞 |

---

## 1. 问题清单总览

| ID | 严重度 | 章节 | 问题 | r3 处理 |
|---|---|---|---|---|
| R2-H1 | 🔴 高 | §4.2 / §4.3 | `text_raw_size` 允许纯图章为 `0` 与 `U+FFFC` 占位规则矛盾 | 修正：有图时 `text_raw_size >= image_count * 3`，仅无图章可为 `0` |
| R2-H2 | 🔴 高 | §7.1 / §7.2 | `ikc_image_blob_cb` 未适配 r2 改成的无状态 `ikb_io_t` | 改为传入 `ikb_sink_fn` 写槽，库自动跟踪偏移与 CRC；补充 `crc32_combine` 支持只写 `dst` |
| R2-H3 | 🔴 高 | §7.3 | `ikb_read_meta` / `ikb_read_toc` 缺 `scratch_alloc`，零 `malloc` 约束下无法实现；缺 `ikb_decode_cover` 与 `ikb_verify_index` | 补齐 `scratch_alloc` 参数，新增 `ikb_decode_cover` 与 `ikb_verify_index` |
| R2-M1 | 🟠 中 | §4.3 / §4.5 | 禁止 `Text` 以 `\n` 结尾与章节末尾 `HR` 空段落规则冲突 | 明确章末不留空段落，转换器忽略章尾装饰性 `<hr/>` |
| R2-M2 | 🟠 中 | §3.1 / §4.5 / §8.3 | `TEXT_VERBATIM` 与控制字符禁令优先级冲突；规范化漏了保留 `U+00AD` 软连字符 | 明确 §3.1 控制字符清洗优先于 `TEXT_VERBATIM`；规范化明确保留 `U+00AD`、`U+2028`、`U+200D` |
| R2-M3 | 🟠 中 | §5.1 / §5.5 / §5.6 | Chapter Index 偏移递增规则未排除缺章；半缺章状态未明文禁止；TOC 指向缺章时的 `text_offset` 未定义 | 限定仅非缺章递增，禁止 `(offset==0)^(size==0)`，缺章 TOC `text_offset` 必须为 `0` |
| R2-M4 | 🟠 中 | §4.2 / §5.2 / §5.4 | `flags` 计数/存在位一致性规则未定；Cover 头部校验规则与 `meta_size` 不含填充说明缺失 | 补齐 flags 一致性不变量、Cover 完整校验规则及 `meta_size` 说明 |
| R2-M5 | 🟠 中 | §7.2 | `ikc_load_meta_and_text` LZ4 读入未含末尾 0 填充、缺 `scratch_alloc==NULL` 行为；`ikc_view_image` 缺 `out_alt` | 明确读入 `meta_text_size - text_offset`、`scratch_alloc==NULL` 回退 `alloc`；补 `out_alt` 并说明非 NUL 结尾 |
| R2-M6 | 🟠 中 | §8.2 | `rd_font_t::prewarm` 缺少字号/样式上下文 | 将 `prewarm` 移至 `rd_face_t` |
| R2-M7 | 🟠 中 | §4.3 / §8.3 | `libreader` 若干排版边界（单行多行内图、嵌套 QUOTE 取 `max(arg)`、块级图禁套 HEADING/CODE_BLOCK、孤字与标题 Keep-with-next 守卫、`-1` 自动间距） | 全部补充明确规则 |
| R2-L1 | 🟡 低 | 全文 / §12.2 | WeRead / `.wrz` / `libweread` / Metalio 470 专有内容散落在开源主规范中 | 统一拆出至 `docs/integration-weread.md`，主规范保持 100% 中立 |
| R2-L2 | 🟡 低 | §4.3 | v1 尚未冻结发布，块级 `kind = 2` 留有“r1 草案遗留”空洞 | 块级 `kind` 顺排为 `1..5`（`6..7` 预留 v2），清理草案历史痕迹 |
| R2-L3 | 🟡 低 | §5.5 | TOC 层级步进 ≤ 1 作为硬约束可能拒读真实脏 EPUB | 改为写端应当规范化（首条 0、步进 ≤ 1），读端宽容不拒整书 |
| R2-L4 | 🟡 低 | §12.2 | 后台 JPEG → `I4` 转码触发策略未定 | 移入 `integration-weread.md`，默认关闭，仅建议充电空闲时可选开启 |

---

## 2. 🔴 高优先级

### R2-H1 `IKC1.text_raw_size` 允许纯图章为 `0` 与 `U+FFFC` 规则矛盾

- **位置**：§4.2 `0x18 text_raw_size`（L298）vs §4.3 (3) 插图规则（L417）
- **问题**：r2 引入了 H1（每张图在 `Text` 中占 1 个 3 字节 `U+FFFC`），但 §4.2 仍保留了 r1 的“(纯图章允许为 0)”。只要 `image_count > 0`，`text_raw_size` 至少为 `image_count * 3`（每两个块级图之间还有 1 字节 `\n`），绝不能为 `0`。
- **r3 处理**：修改 §4.2 说明：`image_count > 0` 时必须满足 `text_raw_size >= image_count * 3`；仅当 `image_count == 0` 时 `text_raw_size` 允许为 `0`。

### R2-H2 `ikc_image_blob_cb` 未同步适配无状态 `ikb_io_t`

- **位置**：§7.1 `ikb_io_t`（L642–L648）vs §7.2 `ikc_write`（L699–L701）
- **问题**：r2 在 M13 中将 `ikb_io_t` 改为无状态 `write_at(ctx, offset, buf, n)`，但 `ikc_image_blob_cb` 仍然只传入 `const ikb_io_t *dst_io`，没有给出当前 Blob 的写入偏移；同时让每个业务回调自行维护 `written` 和 `crc32` 容易出错。另外，`ikc_write` 写完图片 Blob 后需要回填 `Images[]` 并计算覆盖 `[0x40 .. meta_text_size)` 的 `meta_text_crc32`，若要求 `dst` 必须可读会限制只写流场景。
- **r3 处理**：
  - 将回调改为 `ikc_image_blob_cb(uint16_t image_index, ikb_sink_fn write_fn, void *sink, void *ctx)`，由 `libikb` 内部 sink 自动推进写偏移、执行 4 B 对齐填充并增量计算 `data_size` 与 `data_crc32`。
  - 在 `libs/ikb` 内置约 25 行纯 C 的 `ikb_crc32_combine()`，合并 `crc(Tables)` 与先前算出的 `crc(StringPool + Text)`，使 `ikc_write` 仅凭 `write_at` 即可完成，不强依赖 `dst->read_at`。

### R2-H3 `ikb_read_meta` / `ikb_read_toc` 缺少分配器参数；缺 `ikb_decode_cover` 与 `ikb_verify_index`

- **位置**：§7.3 `ikb_book.h`（L708–L717）
- **问题**：
  - `ikb_read_meta` 与 `ikb_read_toc` 没有接收 `ikb_alloc_t` 或调用方缓冲。在 `libikb` 禁止内部调用 `malloc`、MCU 栈预算 < 512 B 的约束下，无法安全读取最长 64 KiB 的 TLV 值或末尾带 StringPool 的 TOC 区并先完成 CRC 校验。
  - `libikb` 为章节图片提供了 `ikc_decode_image`，但封面只有取原始 Blob 的 `ikb_read_cover`，缺少对称的 `ikb_decode_cover`（书架读 `I4 + LZ4_RAW` 封面时调用方不得不手工拼装解压与像素转换）。
  - `ikb_open` 只验 Header，`ikb_get_chapter_entry` 单次读 32 B，缺少显式触发 Level 2 `index_crc32` 全表流式校验的 API。
- **r3 处理**：
  - `ikb_read_meta` 与 `ikb_read_toc` 增加 `const ikb_alloc_t *scratch_alloc` 参数（先校验区段 CRC 再回调，结束后释放临时缓冲）；
  - 新增 `ikb_decode_cover(...)` 与零堆流式校验函数 `ikb_verify_index(const ikb_reader_t *r)`。

---

## 3. 🟠 中优先级

### R2-M1 禁止 `Text` 以 `\n` 结尾与章末 `HR` 规则冲突

- **位置**：§4.3 (1) 规则 5（L363）vs §4.5 规则 1（L414）
- **问题**：`Text` 不得以 `\n` 结尾意味着正文末尾不可能有空段落，因此“正文 + 章末 `<hr/>`”无法满足 `o == text_raw_size && Text[o-1] == '\n'`。
- **r3 处理**：明确 `Text` 末尾不得有空段落；`HR` 只允许出现在空段落（`text_raw_size == 0` 时的唯一空段，或两段正文之间的 `\n\n` 空段），转换器应当丢弃章节末尾的装饰性 `<hr/>`。

### R2-M2 `TEXT_VERBATIM` 与控制字符禁令冲突；规范化漏保留 `U+00AD`

- **位置**：§3.1（L180）、§4.5 规则 6–7（L419–L424）、§8.3 (3)（L881）
- **问题**：
  - 若源文本含 `\r\n` 或代码块外 `\t`，§3.1 禁止其出现，而 §4.5 `TEXT_VERBATIM` 要求“逐字符一致仅允许 `U+FFFC`/`U+2028`”，二者冲突。
  - §4.5 规则 6 剥离零宽格式字符时仅列明保留 `U+200D`，若将 `U+00AD`（软连字符）一并剥离，会导致 §8.3 (3) 的西文软连字符断词永远失效。
- **r3 处理**：明确 §3.1 控制字符约束优先于 `TEXT_VERBATIM`（允许 `\r\n → \n`、独立 `\r → \n` 及代码块外 `\t → 空格`）；规范化明确保留 `U+00AD`、`U+2028`、`U+200D`。

### R2-M3 缺章条件下的 Chapter Index 单调性与 TOC 锚点边界

- **位置**：§5.1（L456）、§5.5（L525）、§5.6（L540）
- **问题**：
  - 多个缺章条目均为 `offset = 0, size = 0`，直接按“偏移严格递增”校验会误报格式错；
  - 未明文禁止 `offset == 0 && size > 0` 或 `offset > 0 && size == 0` 的非法半缺章条目；
  - TOC 条目指向缺章时，未规定 `text_offset` 必须为 `0`。
- **r3 处理**：限定偏移严格递增且互不重叠仅适用于**非缺章**条目；非缺章必须满足 `offset >= 96`、`size >= 64`、均 4 B 对齐且 `offset + size <= file_size`，缺章必须满足 `offset == 0 && size == 0`；指向缺章的 TOC 条目 `text_offset` 必须为 `0`。

### R2-M4 `flags` 存在位一致性、Cover 头部校验与 `meta_size` 说明

- **位置**：§4.2（L293）、§5.2（L464）、§5.3、§5.4（L518）
- **问题**：
  - 未规定 `HAS_COVER`、`HAS_TOC`、`HAS_IMAGES`、`HAS_FOOTNOTES`、`HAS_SPANS`、`HAS_MISSING_CHAPTERS` 与对应字段是否必须严格一致；
  - Cover 区缺少完整的尺寸/长度校验公式；`meta_size` 未明文写“不含末尾对齐填充”。
- **r3 处理**：补齐写端强制一致与读端校验规则；明确 `meta_size` 不含对齐填充；补齐 Cover 校验规则（`cover_size >= 16`、`stride` 精确公式、`raw_size <= max_image_raw_bytes`、`RAW` 时 `cover_size - 16 == raw_size`、`JPEG`/`PNG` 时 `stride == 0 && codec == RAW`）。

### R2-M5 `ikc_load_meta_and_text` 填充字节与 `ikc_view_image` 对称性

- **位置**：§7.2（L670–L685）
- **问题**：
  - `LZ4_RAW` 模式下 `meta_text_crc32` 涵盖 `Text` 末尾 0..3 字节 0 填充，若 `scratch` 仅读 `text_disk_size` 会漏掉末尾填充字节导致 CRC 校验不匹配；此外未规定 `scratch_alloc == NULL` 时的默认行为。
  - `ikc_view_image` 缺少 `const char **out_alt`，与 `ikc_view_footnote` 不对称，且未提醒调用方串池指针不以 `\0` 结尾。
- **r3 处理**：明确 `scratch` 读入 `meta_text_size - text_offset` 字节（校验末尾填充为 `0x00`），`scratch_alloc == NULL` 时回退到 `alloc`；`ikc_view_image` 增加可选 `const char **out_alt` 并注明返回指针非 NUL 结尾。

### R2-M6 `rd_font_t::prewarm` 缺少字号与样式上下文

- **位置**：§8.2（L813）
- **问题**：r2 拆分出 `rd_face_t` 后，不同标题级别和正文对应不同字号 face，但 `prewarm(ctx, utf8, len)` 留在 `rd_font_t` 上且无样式参数，外置 TTF 无法得知应预热哪个字号。
- **r3 处理**：将可选 `prewarm` 回调移至 `rd_face_t` 中。

### R2-M7 `libreader` 排版细节与防退化守卫

- **位置**：§4.3 (1)、§8.3 (1)–(4)
- **问题**：
  1. §8.3 (4) 的 `rd_item_t` 只有单个 `image_index`，未说明一行文字含多个行内 `U+FFFC` 图时如何处理；
  2. 多层嵌套 `QUOTE`（外层 `arg=1`、内层 `arg=2`）在计算缩进时，需明确取活跃 Span 的 **`max(arg)`** 而非累加；块级图段落不应被 `HEADING`/`CODE_BLOCK` 覆盖；
  3. 标题 Keep-with-next 在遇到连续标题、章末标题或后接超大块级图时需防无限换页；
  4. `avoid_lone_last_char` 若无约束地从上一行拉字，可能跨越 `U+2028`、撑破两端对齐上限或把避尾标点滞留在上一行尾；
  5. `rd_layout_cfg_t` 的 `line_gap` / `para_gap` / `cjk_latin_gap` 未区分“显式零间距”与“按字号自动推导”。
- **r3 处理**：
  1. 明确 `rd_item_t.image_index` 仅用于块级图；文本行内可含任意个 `U+FFFC`，由 `rd_shape_line()` 顺序查找 `Images[]` 并逐个回调 `on_image`；
  2. 明确 `QUOTE` 缩进深度 = `max(active QUOTE.arg)`，块级图段落禁止被 `HEADING`/`CODE_BLOCK` 覆盖；
  3. 明确标题 Keep-with-next 仅在“当前页已有非标题内容且后续仍有条目”时触发一次；
  4. 补充 `avoid_lone_last_char` 3 项守卫（上一行为自动折行非 `U+2028`、拉字后上一行 `slack <= 0.35 * avail_w`、上一行新末尾非避尾标点）；
  5. `rd_layout_cfg_t` 间距字段改为 `int16_t`，约定 `< 0`（如 `-1`）表示自动推导，`0` 表示显式零间距。

---

## 4. 🟡 低优先级

### R2-L1 抽离 WeRead 专有集成内容，保持开源规范中立

- **问题**：`PseudoPower/inkbook` 是公开开源仓库，r2 正文仍散落 `.wrz`、`bookId`、`libweread`、`weread-firmware`、`Metalio 470` 等专有表述（r2 §12.2 待决问题 #2）。
- **r3 处理**：将所有 WeRead 与 ESP32 特定固件的迁移路径、UTF-16 进度核对、后台转码与 M4 实机压测计划统一迁入 [`docs/integration-weread.md`](integration-weread.md)；`docs/design.md` 全文保持通用中立，仅在 §10.2 以链接形式引用该文档作为外部在线源集成示例。

### R2-L2 清理块级 Span `kind = 2` 的草案历史空洞

- **位置**：§4.3 (1)（L340）
- **问题**：v1.0 尚未冻结也无历史存量文件，在正式表里为 r1 草案留一个“曾用于软换行”的空洞不必要。
- **r3 处理**：块级 `kind` 顺排为 `1 HEADING`、`2 QUOTE`、`3 CODE_BLOCK`、`4 ALIGN`、`5 HR`（`6 LIST_ITEM`、`7 TABLE` 预留 v2）。

### R2-L3 TOC 层级步进宽容度

- **位置**：§5.5（L528）
- **问题**：真实 EPUB 经常出现 `<h1>` 直接接 `<h3>` 的跳级目录；若读端把“相邻加深 ≤ 1”作为强制格式错会误拒可读书籍。
- **r3 处理**：改为写端应当（SHOULD）规范化（首条为 0，步进 ≤ 1），读端不应仅因层级跳级拒绝整书。

### R2-L4 后台 JPEG → `I4` 转码默认策略

- **位置**：§12.2 待决问题 #4
- **r3 处理**：归入 `docs/integration-weread.md` §4，明确默认关闭，仅建议作为「充电 + 空闲」可选开关，待 M4 实测单页 JPEG 翻页耗时后再决策。
