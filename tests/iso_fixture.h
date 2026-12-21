#pragma once
// Shared in-memory ISO9660 builder for private test directories only.
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
namespace {
constexpr uint32_t kSector = 2048;

void PutLe16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    b[off] = static_cast<uint8_t>(v);
    b[off + 1] = static_cast<uint8_t>(v >> 8);
}
void PutBe16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    b[off] = static_cast<uint8_t>(v >> 8);
    b[off + 1] = static_cast<uint8_t>(v);
}
void PutLe32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    b[off] = static_cast<uint8_t>(v);
    b[off + 1] = static_cast<uint8_t>(v >> 8);
    b[off + 2] = static_cast<uint8_t>(v >> 16);
    b[off + 3] = static_cast<uint8_t>(v >> 24);
}
void PutBoth16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    PutLe16(b, off, v);
    PutBe16(b, off + 2, v);
}
void PutBoth32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    PutLe32(b, off, v);
    PutBe16(b, off + 4, static_cast<uint16_t>(v >> 16));
    PutBe16(b, off + 6, static_cast<uint16_t>(v & 0xFFFF));
}

void AddRecord(std::vector<uint8_t>& dir, const std::string& name,
               uint32_t lba, uint32_t bytes, uint8_t flags) {
    size_t len = 33 + name.size();
    if (len & 1) ++len;
    const size_t pos = dir.size();
    dir.resize(pos + len, 0);
    dir[pos] = static_cast<uint8_t>(len);
    dir[pos + 1] = 0;
    PutBoth32(dir, pos + 2, lba);
    PutBoth32(dir, pos + 10, bytes);
    dir[pos + 25] = flags;
    PutBoth16(dir, pos + 28, 1);
    dir[pos + 32] = static_cast<uint8_t>(name.size());
    std::memcpy(dir.data() + pos + 33, name.data(), name.size());
}

struct IsoBuilder {
    std::vector<uint8_t> data;
    std::string error;

    void Ensure(size_t sectors) {
        if (data.size() < sectors * kSector) data.resize(sectors * kSector, 0);
    }
    void Write(size_t sector, const void* p, size_t n) {
        Ensure(sector + (n + kSector - 1) / kSector);
        std::memcpy(data.data() + sector * kSector, p, n);
    }
    void WriteString(size_t sector, const std::string& s) {
        Write(sector, s.data(), s.size());
    }

    static std::vector<uint8_t> RootRecord(uint32_t lba, uint32_t bytes) {
        std::vector<uint8_t> rec;
        AddRecord(rec, std::string(1, '\0'), lba, bytes, 0x02);
        return rec;
    }

    void MakePvd(bool udf) {
        Ensure(20);
        const size_t p = 16 * kSector;
        data[p] = 1;
        std::memcpy(data.data() + p + 1, "CD001", 5);
        data[p + 6] = 1;
        PutBoth32(data, p + 80, 64);       // volume space size
        PutBoth16(data, p + 120, 1);       // volume set size
        PutBoth16(data, p + 124, 1);       // volume sequence number
        PutBoth16(data, p + 128, 2048);    // logical block size
        const auto root = RootRecord(20, 2048);
        std::memcpy(data.data() + p + 156, root.data(), root.size());
        // terminator
        const size_t t = 17 * kSector;
        data[t] = 255;
        std::memcpy(data.data() + t + 1, "CD001", 5);
        data[t + 6] = 1;
        if (udf) {
            const size_t u = 18 * kSector;
            data[u] = 0;
            std::memcpy(data.data() + u + 1, "NSR02", 5);
            data[u + 6] = 1;
        }
    }

    // 正常 ISO：sources 下放给定的目录项和数据。
    void Make(const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files,
              bool withSources = true, bool udf = false) {
        MakePvd(udf);
        // root directory
        std::vector<uint8_t> root;
        AddRecord(root, std::string(1, '\0'), 20, 2048, 0x02);
        AddRecord(root, std::string(1, '\1'), 20, 2048, 0x02);
        if (withSources) AddRecord(root, "SOURCES", 21, 2048, 0x02);
        Write(20, root.data(), root.size());

        std::vector<uint8_t> sources;
        AddRecord(sources, std::string(1, '\0'), 21, 2048, 0x02);
        AddRecord(sources, std::string(1, '\1'), 20, 2048, 0x02);
        uint32_t next = 30;
        for (const auto& f : files) {
            sources.clear();
            AddRecord(sources, std::string(1, '\0'), 21, 2048, 0x02);
            AddRecord(sources, std::string(1, '\1'), 20, 2048, 0x02);
            // 这一版每个 ISO 只放一个文件；多文件用 AddMulti 单独拼。
            AddRecord(sources, f.first, next, static_cast<uint32_t>(f.second.size()), 0);
            Write(21, sources.data(), sources.size());
            if (!f.second.empty()) Write(next, f.second.data(), f.second.size());
            Ensure(next + (f.second.size() + kSector - 1) / kSector);
            ++next;
        }
        Ensure(40);
    }

    // 多段：同一个名字两条目录项，第一条带 0x80。
    void MakeMultiExtent(const std::string& name, const std::vector<uint8_t>& part1,
                         const std::vector<uint8_t>& part2) {
        MakePvd(false);
        std::vector<uint8_t> root;
        AddRecord(root, std::string(1, '\0'), 20, 2048, 0x02);
        AddRecord(root, std::string(1, '\1'), 20, 2048, 0x02);
        AddRecord(root, "SOURCES", 21, 2048, 0x02);
        Write(20, root.data(), root.size());
        std::vector<uint8_t> sources;
        AddRecord(sources, std::string(1, '\0'), 21, 2048, 0x02);
        AddRecord(sources, std::string(1, '\1'), 20, 2048, 0x02);
        AddRecord(sources, name, 30, static_cast<uint32_t>(part1.size()), 0x80);
        AddRecord(sources, name, 31, static_cast<uint32_t>(part2.size()), 0x00);
        Write(21, sources.data(), sources.size());
        if (!part1.empty()) Write(30, part1.data(), part1.size());
        if (!part2.empty()) Write(31, part2.data(), part2.size());
        Ensure(40);
    }
};
} // namespace
