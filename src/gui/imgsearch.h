#pragma once
// 镜像「搜索」（还原模式第一步的「搜索」按钮）—— 扫描附近目录的 .esd/.wim。
//
// 扫描顺序（用户 2026-12-18 定稿）：
//   1. 单文件先找解压前的原文件目录；已解压程序尊重当前程序目录；
//   2. 同目录的各级上级文件夹，由近到远，只扫每层直属文件；
//   3. 产品目录（默认备份落点），未在上面出现时才追加；
//   4. 最后枚举除系统盘外的本地分区：盘根 + 一、二级子目录。
// 各层均会收集，不因前层命中而跳过后面的数据分区；优先级不按修改时间
// 重排，只有同层内才按修改时间新→旧排列。
#include <functional>
#include <string>
#include <vector>

#include "common/pathutil.h"

namespace imgsearch {

// Directory priority used by Search().  originalDir is the pre-extraction
// single-file folder (empty for an expanded build); executableDir is used as
// the respected program folder when originalDir is empty.  Every parent is
// returned nearest-first up to the drive root, then productDir if it was not
// already present.  Other non-system drives remain a later fallback tier.
inline std::vector<std::wstring> PriorityDirs(
    const std::wstring& executableDir,
    const std::wstring& originalDir,
    const std::wstring& productDir) {
    std::vector<std::wstring> dirs;
    auto clean = [](std::wstring path) {
        while (path.size() > 3 &&
               (path.back() == L'\\' || path.back() == L'/'))
            path.pop_back();
        return path;
    };
    auto add = [&](const std::wstring& raw) {
        const std::wstring path = clean(raw);
        if (path.empty()) return;
        for (const auto& existing : dirs)
            if (existing == path) return;
        dirs.push_back(path);
    };
    std::wstring anchor = clean(originalDir.empty() ? executableDir : originalDir);
    add(anchor);
    while (!anchor.empty()) {
        const std::wstring parent = seedrecover::ParentDir(anchor);
        if (parent.empty() || parent == anchor) break;
        anchor = clean(parent);
        add(anchor);
    }
    add(productDir);
    return dirs;
}

// progress(dirsVisited, currentDir) 在调用线程执行；返回 false = 取消。
using ProgressFn = std::function<bool(int, const std::wstring&)>;
std::vector<std::wstring> Search(ProgressFn progress = {});

}  // namespace imgsearch
