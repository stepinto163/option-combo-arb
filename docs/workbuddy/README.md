# WorkBuddy 成果物目录

> **归属：WorkBuddy 会话产出。** 本目录用于与 Codex / ChatGPT 侧既有成果物明确区分：目录名即归属标识，目录内文件统一 `wb-` 前缀。

## 归属与命名约定

| 项 | 约定 |
| --- | --- |
| 专属目录 | `docs/workbuddy/`，目录内所有文件均为 WorkBuddy 会话产出 |
| 文件命名 | `wb-<主题>-<YYYY-MM-DD>.md`，小写英文连字符；正文首行带 `> **归属：WorkBuddy 会话产出。**` 标记 |
| 分支 | `workbuddy/option-arb-dev` |
| 常驻工作目录 | `D:/workspace/personal/option-arb-workbuddy`（`git worktree`，与主工作区共享 `.git`） |
| 编号命名空间 | `WB-TODO-` 统一待办、`YD-GAP-` 易达遗留问题；不同调研按主题区分，避免串号 |
| 语言 | 中文内容；改动须按 `AGENTS.md` 追加当日备忘与索引 |

主工作区 `D:/workspace/personal/option-combo-arb`（`main`，Codex/ChatGPT 侧）与 `codex/*` 分支**不切换、不覆盖、不强推**。本目录只新增文件，并在既有导航入口补链接，不修改 `docs/design/`、`docs/reports/` 等目录中的既有成果物。

## 成果物索引

| 文件 | 内容 | 日期 |
| --- | --- | --- |
| [WorkBuddy 项目评估与统一待办](wb-project-assessment-2026-12-20.md) | **主整合文档**：交易侧（易达接入/执行链路）评估、投研侧（回测/报告）质量与完成度评估、统一 `WB-TODO-01`—`WB-TODO-14` 清单、依赖链、周一易达确认清单、关键假设参数释义 | 2026-12-20 |

### 建于约定之前的成果物（保留原位）

| 文件 | 说明 |
| --- | --- |
| [易达接入现状调研与遗留问题清单](../design/yd-integration-open-items-2026-12-20.md) | 同为 WorkBuddy 产出，但建于本命名约定确立之前，且已被 `README.md`、`docs/DOCUMENTS.md`、`docs/task-memos/INDEX.md`、当日备忘四处引用，故保留 `docs/design/` 原位不移动、不重命名。其 `YD-GAP-01`—`YD-GAP-17` 是主整合文档 §1.3 的详细证据来源。 |

## 已知状态

`python tools/render_document_index.py --check` 当前报 `文档目录已过期：DOCUMENTS.md`。原因：生成器 `tools/render_document_index.py` 把更新日期硬编码为 2026-12-13、分组列表固定且无 `workbuddy/` 分支，而 `docs/DOCUMENTS.md` 自 12-20 早段起已手工更新并新增条目。本次未修改生成器、未重跑（重跑会一并改写既有 `docs/index.html`），故保持该已知状态。新文档通过 `README.md`、`docs/DOCUMENTS.md` 独立章节、`docs/task-memos/INDEX.md`、当日备忘四个入口可直接找到。如需让可搜索目录 `docs/index.html` 同步纳入，需另行授权改生成器并重跑。

## 落盘规则

每次调研默认**先口头汇报、不落盘**；用户明确说「这次记录下来」才按本约定产出文档，并同步更新四个入口：`README.md`、`docs/DOCUMENTS.md`、`docs/task-memos/INDEX.md`、当日备忘。
