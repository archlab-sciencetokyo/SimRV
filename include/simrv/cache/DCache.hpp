/**
 * @file DCache.hpp
 * @brief Level-1 Data Cache interface.
 */
#pragma once

#include <concepts>
#include <utility>

#include "simrv/CompilerHints.hpp"
#include "simrv/cache/BaseCache.hpp"
#include "simrv/cache/DataPrefetcher.hpp"
#include "simrv/isa/InstructionFields.hpp"
#include "simrv/memory/MemoryUtil.hpp"
#include "simrv/xlen/ScalarTypes.hpp"

namespace simrv::cache {

class DCache : public BaseCache<1024, 64, 8> {
   public:
    DCache() = default;

    [[nodiscard]] auto read(simrv::xlen::PhysAddr addr, simrv::xlen::Word& data, isa::Funct3 funct3)
        -> bool {
        return read(simrv::xlen::VirtAddr{addr.raw()}, addr, data, funct3);
    }
    [[nodiscard]] auto read(simrv::xlen::VirtAddr vaddr, simrv::xlen::PhysAddr addr,
                            simrv::xlen::Word& data, isa::Funct3 funct3) -> bool;
    [[nodiscard]] auto write(simrv::xlen::PhysAddr addr, simrv::xlen::Word data, isa::Funct3 funct3,
                             bool* out_first_write = nullptr) -> bool {
        return write(simrv::xlen::VirtAddr{addr.raw()}, addr, data, funct3, out_first_write);
    }
    [[nodiscard]] auto write(simrv::xlen::VirtAddr vaddr, simrv::xlen::PhysAddr addr,
                             simrv::xlen::Word data, isa::Funct3 funct3,
                             bool* out_first_write = nullptr) -> bool;

    template <std::integral I, typename... Args>
    auto read(I, Args&&...) = delete;
    template <std::integral I, typename... Args>
    auto write(I, Args&&...) = delete;

    [[nodiscard]] auto prefetcher() noexcept -> DataPrefetcher& { return prefetcher_; }
    [[nodiscard]] auto prefetcher() const noexcept -> const DataPrefetcher& { return prefetcher_; }

    auto zero_line(simrv::xlen::PhysAddr paddr) -> bool {
        if (is_vivt_tagging()) {
            const auto physical_line = paddr & ~static_cast<simrv::xlen::Address>(line_mask());
            bool found = false;
            for (uint32_t set_idx = 0; set_idx < active_sets_; ++set_idx) {
                auto* line_ptr = &lines_[set_idx * active_ways_];
                for (uint32_t way = 0; way < active_ways_; ++way) {
                    auto& cache_line = line_ptr[way];
                    if (cache_line.valid && cache_line.physical_line == physical_line) {
                        std::memset(cache_line.data.data(), 0, line_bytes());
                        cache_line.state = simrv::memory::MesiState::Modified;
                        cache_line.last_used = ++access_tick_;
                        found = true;
                    }
                }
            }
            if (found) {
                ++hits_;
                last_access_was_hit_ = true;
                last_hit_way_ = 0xFFFFFFFF;
            }
            return found;
        }
        const auto tag = get_phys_line_tag(paddr);
        const auto zero_set = [&](uint32_t set_idx) -> bool {
            auto* line_ptr = &lines_[set_idx * active_ways_];
            for (uint32_t w = 0; w < active_ways_; ++w) {
                auto& l = line_ptr[w];
                if (l.matches(tag)) {
                    std::memset(l.data.data(), 0, line_bytes());
                    l.state = simrv::memory::MesiState::Modified;
                    l.last_used = ++access_tick_;
                    ++hits_;
                    last_access_was_hit_ = true;
                    last_hit_way_ = w;
                    return true;
                }
            }
            return false;
        };
        if (indexing_mode_ == simrv::memory::CacheIndexingMode::Vipt && has_vipt_synonyms()) {
            bool found = false;
            for_each_vipt_candidate_set(paddr, [&](uint32_t set_idx) {
                if (!found && zero_set(set_idx)) found = true;
            });
            return found;
        }
        return zero_set(get_set_index(paddr));
    }

    template <std::integral I>
    auto zero_line(I) = delete;

    auto handle_probe(const simrv::memory::TlChannelB& req, simrv::memory::TlChannelC& resp,
                      std::array<simrv::xlen::Byte, kLineBytes>& dirty_data) -> bool;

   private:
    DataPrefetcher prefetcher_{};
};

inline auto DCache::read(simrv::xlen::VirtAddr vaddr, simrv::xlen::PhysAddr paddr,
                         simrv::xlen::Word& data, isa::Funct3 operation) -> bool {
    const auto addr = paddr.raw();
    const auto funct3 = std::to_underlying(operation);
    if (simrv::compiler::unlikely(prefetcher_.is_enabled())) {
        (void)prefetcher_.observe(paddr, line_bytes());
    }
    const unsigned size_bytes = 1u << (funct3 & 0x3u);
    // A native RV32 cache result holds at most four bytes. Wider FP/vector accesses
    // are split by their callers; reject a direct oversized request without copying.
    if constexpr (!simrv::xlen::kIsXLen64) {
        if (simrv::compiler::unlikely(size_bytes > sizeof(simrv::xlen::Word))) {
            ++misses_;
            last_access_was_hit_ = false;
            last_hit_way_ = 0xFFFFFFFF;
            return false;
        }
    }
    auto [set_idx, w, cache_line] = find_line_for_access(vaddr, paddr);
    (void)set_idx;
    if (simrv::compiler::likely(cache_line != nullptr)) {
        const uint32_t byte_offset = addr & line_mask();
        if (simrv::compiler::unlikely(byte_offset + size_bytes > line_bytes())) {
            ++misses_;
            last_access_was_hit_ = false;
            last_hit_way_ = 0xFFFFFFFF;
            return false;
        }

        simrv::xlen::Word raw = 0;
        std::memcpy(&raw, cache_line->data.data() + byte_offset, size_bytes);
        data = simrv::memory::extend_loaded_value(raw, static_cast<uint8_t>(funct3));

        if (simrv::compiler::unlikely(cache_line->is_prefetched)) {
            prefetcher_.record_prefetch_hit();
            cache_line->is_prefetched = false;
        }

        cache_line->last_used = ++access_tick_;
        ++hits_;
        last_access_was_hit_ = true;
        last_hit_way_ = w;
        return true;
    }
    ++misses_;
    last_access_was_hit_ = false;
    last_hit_way_ = 0xFFFFFFFF;
    return false;
}

inline auto DCache::write(simrv::xlen::VirtAddr vaddr, simrv::xlen::PhysAddr paddr,
                          simrv::xlen::Word data, isa::Funct3 operation, bool* out_first_write)
    -> bool {
    const auto addr = paddr.raw();
    const auto funct3 = std::to_underlying(operation);
    if (simrv::compiler::unlikely(prefetcher_.is_enabled())) {
        (void)prefetcher_.observe(paddr, line_bytes());
    }
    const unsigned size_bytes = 1u << (funct3 & 0x3u);
    // A native RV32 cache result holds at most four bytes. Wider FP/vector accesses
    // are split by their callers; reject a direct oversized request without copying.
    if constexpr (!simrv::xlen::kIsXLen64) {
        if (simrv::compiler::unlikely(size_bytes > sizeof(simrv::xlen::Word))) {
            ++misses_;
            last_access_was_hit_ = false;
            last_hit_way_ = 0xFFFFFFFF;
            return false;
        }
    }
    const uint32_t byte_offset = addr & line_mask();

    if (simrv::compiler::likely(byte_offset + size_bytes <= line_bytes())) {
        auto [set_idx, w, cache_line] = find_line_for_access(vaddr, paddr);
        (void)set_idx;
        if (cache_line != nullptr) {
            // Exclusive and Modified both carry TileLink Trunk permission.
            if (cache_line->state == simrv::memory::MesiState::Exclusive ||
                cache_line->state == simrv::memory::MesiState::Modified) {
                if (out_first_write != nullptr) {
                    *out_first_write = (cache_line->state == simrv::memory::MesiState::Exclusive);
                }
                std::memcpy(cache_line->data.data() + byte_offset, &data, size_bytes);
                cache_line->state = simrv::memory::MesiState::Modified;
                cache_line->last_used = ++access_tick_;
                ++hits_;
                last_access_was_hit_ = true;
                last_hit_way_ = w;
                return true;
            }
            // A Shared line requires a BtoT AcquirePerm upgrade.
        }
        ++misses_;
        last_access_was_hit_ = false;
        last_hit_way_ = 0xFFFFFFFF;
        return false;
    }

    // Crosses cache line boundary
    ++misses_;
    last_access_was_hit_ = false;
    last_hit_way_ = 0xFFFFFFFF;
    return false;
}

}  // namespace simrv::cache
