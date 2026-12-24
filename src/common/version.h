#pragma once
// 仅在本地从源码生成单个 EXE。SEEDRECOVER_VERSION 供日志、救援握手与固定文件版本使用。
// 正式版公开名称由上游版本和修订号生成；懒人版界面只显示名称，不展示构建号。
// 变更上游时先更新 SEEDRECOVER_UPSTREAM，修订号从 1 开始。
#define SEEDRECOVER_UPSTREAM "1.0.1.81"
#define SEEDRECOVER_REVISION 1
#define SEEDRECOVER_MAJOR 1
#define SEEDRECOVER_MINOR 0
#define SEEDRECOVER_PATCH 1  // 批次：较大功能/修复批次递增；常规出包不动
// 第四位：构建号。**用户 2026-11-18 定稿：每次出包 +1**；RC 显示号不跟着变，
// 这样日志/属性页/文件名能区分"同一个 RC 里的第几个构建"。
#define SEEDRECOVER_BUILD 85
#define SEEDRECOVER_RC 0      // 保留原有内部字段，显示规则见文件顶部

// 内部四段串（日志 / version.json / 救援载荷构建戳 / 文件名）
#define SEEDRECOVER_VERSION "1.0.1.85"
// 界面显示串（不带文件名；文件名见上）
#define SEEDRECOVER_DISPLAY "v1.0.1.81-1"

// 宽串形态：把窄串字面量加上 L 前缀（两级宏，避免 ## 阻止展开）。
#define SEEDRECOVER_WIDEN2(x) L##x
#define SEEDRECOVER_WIDEN(x) SEEDRECOVER_WIDEN2(x)
#define SEEDRECOVER_VERSION_W SEEDRECOVER_WIDEN(SEEDRECOVER_VERSION)
#define SEEDRECOVER_DISPLAY_W SEEDRECOVER_WIDEN(SEEDRECOVER_DISPLAY)
#define SEEDRECOVER_CONTRACT_VERSION 1
// CLI 自检输出里的程序内名（ASCII，不含渠道/版本）。
#define SEEDRECOVER_NAME "SeedRecover"
// ── VERSIONINFO（exe 属性「详细信息」）用的品牌字段 ────────────────
// 只在这里写一份：tools/gen-versioninfo.py 生成 .rc 时从这里读，
// 公司名/版权沿用仓库 LICENSE（作者 DreamGrain，Apache-2.0；上游 MIT 声明见 NOTICE），不要另编。
#define SEEDRECOVER_PRODUCT   "芥子还原 · 正式版"
// 标题旁朱红印章内的固定单字（品牌印记，不随界面语言翻译）
#define SEEDRECOVER_SEAL      L"归"
#define SEEDRECOVER_COMPANY   "DreamGrain"
#define SEEDRECOVER_COPYRIGHT "Copyright (c) 2026 DreamGrain. Apache-2.0 License"
