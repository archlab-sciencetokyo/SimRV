/**
 * @file BaseCache.hpp
 * @brief Base Level-1 Cache template class.
 */
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <optional>
#include <tuple>
#include <utility>

#if __has_include(<mdspan>)
#include <mdspan>
#define SIMRV_HAS_STD_MDSPAN 1
#else
#include "simrv/compat/Mdspan.hpp"
#define SIMRV_HAS_STD_MDSPAN 0
#endif

#include "simrv/CompilerHints.hpp"
#include "simrv/memory/Bus.hpp"
#include "simrv/xlen/AddressTypes.hpp"
#include "simrv/xlen/ScalarTypes.hpp"

namespace simrv::cache {

template <uint32_t NumLines = 32, uint32_t LineBytes = 64, uint32_t Ways = 4>
class BaseCache {
   public:
    static constexpr uint32_t kNumLines = NumLines;
    static constexpr uint32_t kLineBytes = LineBytes;
    static constexpr uint32_t kLineShift = std::bit_width(LineBytes) - 1u;
    static constexpr uint32_t kWays = Ways;
    static constexpr uint32_t kNumSets = kNumLines / kWays;
    static constexpr uint32_t kSetMask = kNumSets - 1;

    /**
     * @struct CacheLine
     * @brief Aligned L1 cache line entry with explicit Illinois MESI state.
     */
    struct alignas(64) CacheLine {
        simrv::xlen::Word tag_bits =
            ~simrv::xlen::Word{0};  ///< Raw tag bits for matching (offset 0, 8B RV64 / 4B RV32)
        uint64_t last_used = 0;     ///< Timestamp tick for LRU eviction (8 bytes, offset 8)
        bool valid = false;         ///< Cache line validity bit (1 byte, offset 16)
        simrv::memory::MesiState state =
            simrv::memory::MesiState::Invalid;  ///< MESI state (offset 17)
        bool is_prefetched = false;             ///< Prefetched line indicator (1 byte, offset 18)
        simrv::memory::CacheTagKind tag_kind =
            simrv::memory::CacheTagKind::Physical;  ///< Tag address domain (1 byte, offset 19)
        std::array<uint8_t, 4> padding{};           ///< Explicit padding (offset 20..23)
        simrv::xlen::PhysAddr physical_line{};      ///< Physical line address for coherence/WB
        alignas(16)
            std::array<simrv::xlen::Byte, kLineBytes> data{};  ///< 16-byte aligned payload buffer
                                                               ///< Payload starts at offset 32.

        [[nodiscard]] constexpr auto line_tag() const noexcept -> simrv::memory::CacheLineTag {
            return simrv::memory::CacheLineTag{.raw = tag_bits, .kind = tag_kind};
        }
        constexpr void set_line_tag(simrv::memory::CacheLineTag new_tag) noexcept {
            tag_bits = new_tag.raw;
            tag_kind = new_tag.kind;
        }
        [[nodiscard]] constexpr auto matches(simrv::memory::CacheLineTag query) const noexcept
            -> bool {
            return valid && tag_kind == query.kind && tag_bits == query.raw;
        }
    };

    struct EvictedLine {
        simrv::xlen::PhysAddr address{};
        simrv::memory::MesiState state = simrv::memory::MesiState::Invalid;
        std::array<simrv::xlen::Byte, kLineBytes> data{};
    };

#if SIMRV_HAS_STD_MDSPAN
    using CacheView = std::mdspan<CacheLine, std::dextents<uint32_t, 2>>;
    using ConstCacheView = std::mdspan<const CacheLine, std::dextents<uint32_t, 2>>;
#else
    using CacheView = simrv::compat::Mdspan2D<CacheLine>;
    using ConstCacheView = simrv::compat::Mdspan2D<const CacheLine>;
#endif

#undef SIMRV_HAS_STD_MDSPAN

    [[nodiscard]] constexpr auto cache_view() noexcept -> CacheView {
        return CacheView(lines_.data(), active_sets_, active_ways_);
    }
    [[nodiscard]] constexpr auto cache_view() const noexcept -> ConstCacheView {
        return ConstCacheView(lines_.data(), active_sets_, active_ways_);
    }
    [[nodiscard]] constexpr auto line(uint32_t set_idx, uint32_t way) noexcept -> CacheLine& {
        return lines_[set_idx * active_ways_ + way];
    }
    [[nodiscard]] constexpr auto line(uint32_t set_idx, uint32_t way) const noexcept
        -> const CacheLine& {
        return lines_[set_idx * active_ways_ + way];
    }

    BaseCache() = default;

    /// Configure the active BRAM-visible portion of the fixed maximum backing store.  Keeping
    /// storage bounded gives FPGA-style models deterministic resource limits while allowing
    /// profile changes to alter set/way/line geometry at runtime.
    [[nodiscard]] auto configure(uint32_t capacity_bytes, uint32_t associativity,
                                 uint32_t line_bytes = LineBytes) -> bool {
        if (capacity_bytes == 0 || associativity == 0 || line_bytes < 16 ||
            line_bytes > kLineBytes || !std::has_single_bit(line_bytes) ||
            !std::has_single_bit(capacity_bytes) || !std::has_single_bit(associativity) ||
            associativity > kWays || capacity_bytes > kNumLines * line_bytes ||
            capacity_bytes < associativity * line_bytes) {
            return false;
        }
        const uint32_t lines = capacity_bytes / line_bytes;
        if (!std::has_single_bit(lines) || lines > kNumLines || lines % associativity != 0 ||
            !std::has_single_bit(lines / associativity)) {
            return false;
        }
        active_lines_ = lines;
        active_ways_ = associativity;
        active_sets_ = lines / associativity;
        active_line_bytes_ = line_bytes;
        active_line_shift_ = static_cast<uint32_t>(std::bit_width(line_bytes) - 1u);
        active_line_mask_ = line_bytes - 1u;
        flush(true);
        return true;
    }
    [[nodiscard]] auto capacity_bytes() const -> uint32_t {
        return active_lines_ * active_line_bytes_;
    }
    [[nodiscard]] auto line_bytes() const noexcept -> uint32_t { return active_line_bytes_; }
    [[nodiscard]] auto line_shift() const noexcept -> uint32_t { return active_line_shift_; }
    [[nodiscard]] auto line_mask() const noexcept -> uint32_t { return active_line_mask_; }
    [[nodiscard]] auto associativity() const -> uint32_t { return active_ways_; }
    [[nodiscard]] auto set_count() const -> uint32_t { return active_sets_; }
    void set_indexing_mode(simrv::memory::CacheIndexingMode mode) noexcept {
        indexing_mode_ = mode;
    }
    [[nodiscard]] auto indexing_mode() const noexcept -> simrv::memory::CacheIndexingMode {
        return indexing_mode_;
    }
    void set_vipt_indexing(bool enabled) noexcept {
        if (enabled) {
            if (indexing_mode_ == simrv::memory::CacheIndexingMode::Pipt) {
                indexing_mode_ = simrv::memory::CacheIndexingMode::Vipt;
            }
        } else {
            indexing_mode_ = simrv::memory::CacheIndexingMode::Pipt;
        }
    }
    [[nodiscard]] auto is_vipt_indexing() const noexcept -> bool {
        return indexing_mode_ != simrv::memory::CacheIndexingMode::Pipt;
    }
    void set_vivt_tagging(bool enabled) noexcept {
        if (enabled) {
            indexing_mode_ = simrv::memory::CacheIndexingMode::Vivt;
        } else if (indexing_mode_ == simrv::memory::CacheIndexingMode::Vivt) {
            indexing_mode_ = simrv::memory::CacheIndexingMode::Vipt;
        }
    }
    [[nodiscard]] auto is_vivt_tagging() const noexcept -> bool {
        return indexing_mode_ == simrv::memory::CacheIndexingMode::Vivt;
    }

    void insert(simrv::xlen::PhysAddr address, const simrv::xlen::Byte* line_data,
                simrv::memory::MesiState init_state = simrv::memory::MesiState::Exclusive) {
        insert(simrv::xlen::VirtAddr{address.raw()}, address, line_data, init_state);
    }

    void insert(simrv::xlen::VirtAddr vaddr, simrv::xlen::PhysAddr address,
                const simrv::xlen::Byte* line_data,
                simrv::memory::MesiState init_state = simrv::memory::MesiState::Exclusive) {
        const auto physical_line = address & ~static_cast<simrv::xlen::Address>(active_line_mask_);
        ++access_tick_;
        const uint32_t set_idx = get_set_index(vaddr, address);
        const auto tag = get_access_tag(vaddr, address);
        const simrv::xlen::Byte* effective_data = line_data;
        simrv::memory::MesiState effective_state = init_state;
        std::array<simrv::xlen::Byte, kLineBytes> migrated_dirty_data{};
        if (indexing_mode_ == simrv::memory::CacheIndexingMode::Vipt && has_vipt_synonyms() &&
            init_state != simrv::memory::MesiState::Invalid) {
            if (relocate_vipt_synonyms(tag, set_idx, migrated_dirty_data)) {
                effective_data = migrated_dirty_data.data();
                effective_state = simrv::memory::MesiState::Modified;
            }
        }
        CacheLine* const set_base = &lines_[set_idx * active_ways_];
        CacheLine* victim = nullptr;
        uint32_t victim_way = 0;
        uint64_t oldest_tick = UINT64_MAX;
        uint32_t first_invalid_way = 0xFFFFFFFF;

        for (uint32_t w = 0; w < active_ways_; ++w) {
            CacheLine& l = set_base[w];
            if (l.matches(tag)) {
                victim = &l;
                victim_way = w;
                break;
            }
            if (!l.valid && first_invalid_way == 0xFFFFFFFF) {
                first_invalid_way = w;
            } else if (l.valid && l.last_used < oldest_tick) {
                oldest_tick = l.last_used;
                victim_way = w;
            }
        }

        if (victim == nullptr) {
            if (first_invalid_way != 0xFFFFFFFF) {
                victim_way = first_invalid_way;
            }
            victim = &set_base[victim_way];
        }

        last_eviction_.reset();
        if (victim->valid) {
            ++replacements_;
            last_evicted_tag_ = victim->line_tag();
            last_eviction_ = EvictedLine{
                .address = victim->physical_line, .state = victim->state, .data = victim->data};
        } else {
            last_evicted_tag_ = simrv::memory::CacheLineTag::invalid();
        }
        last_replaced_set_ = set_idx;
        last_replaced_way_ = victim_way;
        last_inserted_tag_ = tag;
        last_accessed_set_ = set_idx;
        last_access_was_hit_ = false;
        last_hit_way_ = 0xFFFFFFFF;

        victim->set_line_tag(tag);
        victim->physical_line = physical_line;
        victim->valid = (effective_state != simrv::memory::MesiState::Invalid);
        victim->state = effective_state;
        victim->last_used = access_tick_;
        std::memcpy(victim->data.data(), effective_data, active_line_bytes_);
    }

    void flush(bool clear_stats = false) {
        std::ranges::fill(lines_, CacheLine{});
        last_replaced_set_ = 0xFFFFFFFF;
        last_replaced_way_ = 0xFFFFFFFF;
        last_evicted_tag_ = simrv::memory::CacheLineTag::invalid();
        last_inserted_tag_ = simrv::memory::CacheLineTag::invalid();
        last_eviction_.reset();
        last_accessed_set_ = 0xFFFFFFFF;
        last_access_was_hit_ = false;
        last_hit_way_ = 0xFFFFFFFF;
        if (clear_stats) {
            reset_stats();
        }
    }

    void reset_stats() {
        hits_ = 0;
        misses_ = 0;
        access_tick_ = 0;
        replacements_ = 0;
    }

    [[nodiscard]] auto hit_count() const -> uint64_t { return hits_; }
    [[nodiscard]] auto miss_count() const -> uint64_t { return misses_; }
    [[nodiscard]] auto replacement_count() const -> uint64_t { return replacements_; }
    [[nodiscard]] auto last_replaced_set() const -> uint32_t { return last_replaced_set_; }
    [[nodiscard]] auto last_replaced_way() const -> uint32_t { return last_replaced_way_; }
    [[nodiscard]] auto last_evicted_tag() const -> simrv::xlen::PhysAddr {
        return last_evicted_tag_.as_phys();
    }
    [[nodiscard]] auto last_evicted_tag_entry() const -> simrv::memory::CacheLineTag {
        return last_evicted_tag_;
    }
    [[nodiscard]] auto last_inserted_tag() const -> simrv::xlen::PhysAddr {
        return last_inserted_tag_.as_phys();
    }
    [[nodiscard]] auto last_inserted_tag_entry() const -> simrv::memory::CacheLineTag {
        return last_inserted_tag_;
    }
    auto take_last_eviction() -> std::optional<EvictedLine> {
        return std::exchange(last_eviction_, std::nullopt);
    }

    [[nodiscard]] auto is_line_valid(uint32_t set_idx, uint32_t way_idx) const -> bool {
        if (set_idx < active_sets_ && way_idx < active_ways_) {
            return line(set_idx, way_idx).valid;
        }
        return false;
    }
    [[nodiscard]] auto get_line_tag(uint32_t set_idx, uint32_t way_idx) const
        -> simrv::xlen::PhysAddr {
        if (set_idx < active_sets_ && way_idx < active_ways_) {
            return line(set_idx, way_idx).physical_line;
        }
        return ~simrv::xlen::PhysAddr{0};
    }
    [[nodiscard]] auto get_line_tag_entry(uint32_t set_idx, uint32_t way_idx) const
        -> simrv::memory::CacheLineTag {
        if (set_idx < active_sets_ && way_idx < active_ways_) {
            return line(set_idx, way_idx).line_tag();
        }
        return simrv::memory::CacheLineTag::invalid();
    }
    [[nodiscard]] auto get_line_physical_line(uint32_t set_idx, uint32_t way_idx) const
        -> simrv::xlen::PhysAddr {
        if (set_idx < active_sets_ && way_idx < active_ways_) {
            return line(set_idx, way_idx).physical_line;
        }
        return ~simrv::xlen::PhysAddr{0};
    }
    [[nodiscard]] auto get_line_state(uint32_t set_idx, uint32_t way_idx) const
        -> simrv::memory::MesiState {
        if (set_idx < active_sets_ && way_idx < active_ways_) {
            return line(set_idx, way_idx).state;
        }
        return simrv::memory::MesiState::Invalid;
    }
    [[nodiscard]] auto is_line_dirty(uint32_t set_idx, uint32_t way_idx) const -> bool {
        if (set_idx < active_sets_ && way_idx < active_ways_) {
            return line(set_idx, way_idx).state == simrv::memory::MesiState::Modified;
        }
        return false;
    }
    [[nodiscard]] auto is_line_prefetched(uint32_t set_idx, uint32_t way_idx) const -> bool {
        if (set_idx < active_sets_ && way_idx < active_ways_) {
            return line(set_idx, way_idx).is_prefetched;
        }
        return false;
    }
    [[nodiscard]] auto get_line_last_used(uint32_t set_idx, uint32_t way_idx) const -> uint64_t {
        if (set_idx < active_sets_ && way_idx < active_ways_) {
            return line(set_idx, way_idx).last_used;
        }
        return 0;
    }
    [[nodiscard]] auto get_line_data(uint32_t set_idx, uint32_t way_idx) const
        -> const std::array<simrv::xlen::Byte, kLineBytes>* {
        if (set_idx < active_sets_ && way_idx < active_ways_) {
            return &line(set_idx, way_idx).data;
        }
        return nullptr;
    }

    template <uint32_t ActiveWays>
    [[nodiscard]] constexpr auto find_matching_line_impl(this auto& self, uint32_t set_idx,
                                                         simrv::memory::CacheLineTag tag) noexcept {
        using LinePtr = decltype(&self.lines_[0]);
        if (simrv::compiler::unlikely(set_idx >= self.active_sets_)) {
            return std::pair<uint32_t, LinePtr>{0xFFFFFFFF, nullptr};
        }
        if constexpr (ActiveWays == 1) {
            auto& l = self.lines_[set_idx];
            if (simrv::compiler::likely(l.matches(tag) &&
                                        l.state != simrv::memory::MesiState::Invalid)) {
                return std::pair<uint32_t, LinePtr>{0u, &l};
            }
            return std::pair<uint32_t, LinePtr>{0xFFFFFFFF, nullptr};
        } else {
            auto* line_ptr = &self.lines_[set_idx * ActiveWays];
            // Direct MRU fast path: check last hit way first when accessing the same set.
            if (self.last_access_was_hit_ && set_idx == self.last_accessed_set_ &&
                self.last_hit_way_ < ActiveWays) {
                auto& l = line_ptr[self.last_hit_way_];
                if (simrv::compiler::likely(l.matches(tag) &&
                                            l.state != simrv::memory::MesiState::Invalid)) {
                    return std::pair<uint32_t, LinePtr>{self.last_hit_way_, &l};
                }
            }

            for (uint32_t w = 0; w < ActiveWays; ++w) {
                auto& l = line_ptr[w];
                if (l.matches(tag) && l.state != simrv::memory::MesiState::Invalid) {
                    return std::pair<uint32_t, LinePtr>{w, &l};
                }
            }
            return std::pair<uint32_t, LinePtr>{0xFFFFFFFF, nullptr};
        }
    }

    [[nodiscard]] constexpr auto find_matching_line(this auto& self, uint32_t set_idx,
                                                    simrv::memory::CacheLineTag tag) noexcept {
        switch (self.active_ways_) {
            case 1:
                if constexpr (1 <= kWays)
                    return self.template find_matching_line_impl<1>(set_idx, tag);
                break;
            case 2:
                if constexpr (2 <= kWays)
                    return self.template find_matching_line_impl<2>(set_idx, tag);
                break;
            case 4:
                if constexpr (4 <= kWays)
                    return self.template find_matching_line_impl<4>(set_idx, tag);
                break;
            case 8:
                if constexpr (8 <= kWays)
                    return self.template find_matching_line_impl<8>(set_idx, tag);
                break;
            default:
                break;
        }
        using LinePtr = decltype(&self.lines_[0]);
        if (simrv::compiler::unlikely(set_idx >= self.active_sets_)) {
            return std::pair<uint32_t, LinePtr>{0xFFFFFFFF, nullptr};
        }
        auto* line_ptr = &self.lines_[set_idx * self.active_ways_];
        for (uint32_t w = 0; w < self.active_ways_; ++w) {
            auto& l = line_ptr[w];
            if (l.matches(tag) && l.state != simrv::memory::MesiState::Invalid) {
                return std::pair<uint32_t, LinePtr>{w, &l};
            }
        }
        return std::pair<uint32_t, LinePtr>{0xFFFFFFFF, nullptr};
    }

    [[nodiscard]] constexpr auto find_matching_line(this auto& self, uint32_t set_idx,
                                                    simrv::memory::CacheTag tag) noexcept {
        return self.find_matching_line(set_idx, simrv::memory::CacheLineTag::from_phys(tag));
    }

    [[nodiscard]] constexpr auto find_way(uint32_t set_idx,
                                          simrv::memory::CacheLineTag tag) const noexcept
        -> std::optional<uint32_t> {
        const auto [w, line_ptr] = find_matching_line(set_idx, tag);
        if (line_ptr != nullptr) return w;
        return std::nullopt;
    }

    [[nodiscard]] constexpr auto find_way(uint32_t set_idx,
                                          simrv::memory::CacheTag tag) const noexcept
        -> std::optional<uint32_t> {
        return find_way(set_idx, simrv::memory::CacheLineTag::from_phys(tag));
    }

    [[nodiscard]] auto line_state(simrv::xlen::PhysAddr address) const -> simrv::memory::MesiState {
        if (is_vivt_tagging()) {
            const auto physical_line =
                address & ~static_cast<simrv::xlen::Address>(active_line_mask_);
            for (uint32_t set_idx = 0; set_idx < active_sets_; ++set_idx) {
                const auto* line_ptr = &lines_[set_idx * active_ways_];
                for (uint32_t way = 0; way < active_ways_; ++way) {
                    const auto& cache_line = line_ptr[way];
                    if (cache_line.valid && cache_line.physical_line == physical_line) {
                        return cache_line.state;
                    }
                }
            }
            return simrv::memory::MesiState::Invalid;
        }
        const auto tag = get_phys_line_tag(address);
        if (indexing_mode_ == simrv::memory::CacheIndexingMode::Vipt && has_vipt_synonyms()) {
            auto result = simrv::memory::MesiState::Invalid;
            for_each_vipt_candidate_set(address, [&](uint32_t set_idx) {
                if (result != simrv::memory::MesiState::Invalid) return;
                const auto [w, line_ptr] = find_matching_line(set_idx, tag);
                if (line_ptr != nullptr) result = line_ptr->state;
            });
            return result;
        }
        const uint32_t set_idx = get_set_index(address);
        const auto [w, line_ptr] = find_matching_line(set_idx, tag);
        if (line_ptr != nullptr) {
            return line_ptr->state;
        }
        return simrv::memory::MesiState::Invalid;
    }

    auto upgrade_line_state(simrv::xlen::PhysAddr address, simrv::memory::MesiState new_state)
        -> bool {
        if (is_vivt_tagging()) {
            const auto physical_line =
                address & ~static_cast<simrv::xlen::Address>(active_line_mask_);
            bool found = false;
            for (uint32_t set_idx = 0; set_idx < active_sets_; ++set_idx) {
                auto* line_ptr = &lines_[set_idx * active_ways_];
                for (uint32_t way = 0; way < active_ways_; ++way) {
                    auto& cache_line = line_ptr[way];
                    if (cache_line.valid && cache_line.physical_line == physical_line) {
                        cache_line.state = new_state;
                        cache_line.last_used = ++access_tick_;
                        found = true;
                    }
                }
            }
            return found;
        }
        const auto tag = get_phys_line_tag(address);
        if (indexing_mode_ == simrv::memory::CacheIndexingMode::Vipt && has_vipt_synonyms()) {
            bool found = false;
            for_each_vipt_candidate_set(address, [&](uint32_t set_idx) {
                if (found) return;
                const auto [w, line_ptr] = find_matching_line(set_idx, tag);
                if (line_ptr != nullptr) {
                    line_ptr->state = new_state;
                    line_ptr->last_used = ++access_tick_;
                    found = true;
                }
            });
            return found;
        }
        const uint32_t set_idx = get_set_index(address);
        const auto [w, line_ptr] = find_matching_line(set_idx, tag);
        if (line_ptr != nullptr) {
            line_ptr->state = new_state;
            line_ptr->last_used = ++access_tick_;
            return true;
        }
        return false;
    }

    auto probe_line(simrv::xlen::PhysAddr address, simrv::memory::MesiState target_state,
                    std::array<simrv::xlen::Byte, kLineBytes>* out_dirty_data = nullptr) -> bool {
        if (is_vivt_tagging()) {
            const auto physical_line =
                address & ~static_cast<simrv::xlen::Address>(active_line_mask_);
            bool found = false;
            bool copied_dirty_data = false;
            for (uint32_t set_idx = 0; set_idx < active_sets_; ++set_idx) {
                auto* line_ptr = &lines_[set_idx * active_ways_];
                for (uint32_t way = 0; way < active_ways_; ++way) {
                    auto& cache_line = line_ptr[way];
                    if (!cache_line.valid || cache_line.physical_line != physical_line) continue;
                    if (cache_line.state == simrv::memory::MesiState::Modified &&
                        out_dirty_data != nullptr && !copied_dirty_data) {
                        std::memcpy(out_dirty_data->data(), cache_line.data.data(),
                                    active_line_bytes_);
                        copied_dirty_data = true;
                    }
                    cache_line.state = target_state;
                    if (target_state == simrv::memory::MesiState::Invalid) cache_line.valid = false;
                    found = true;
                }
            }
            return found;
        }
        const auto tag = get_phys_line_tag(address);
        const auto probe_set = [&](uint32_t set_idx) -> bool {
            auto* line_ptr = &lines_[set_idx * active_ways_];
            for (uint32_t w = 0; w < active_ways_; ++w) {
                auto& l = line_ptr[w];
                if (l.matches(tag)) {
                    if (l.state == simrv::memory::MesiState::Modified &&
                        out_dirty_data != nullptr) {
                        std::memcpy(out_dirty_data->data(), l.data.data(), active_line_bytes_);
                    }
                    l.state = target_state;
                    if (target_state == simrv::memory::MesiState::Invalid) {
                        l.valid = false;
                    }
                    return true;
                }
            }
            return false;
        };
        if (indexing_mode_ == simrv::memory::CacheIndexingMode::Vipt && has_vipt_synonyms()) {
            bool found = false;
            for_each_vipt_candidate_set(address, [&](uint32_t set_idx) {
                if (probe_set(set_idx)) found = true;
            });
            return found;
        }
        return probe_set(get_set_index(address));
    }

    template <std::integral I, typename... Args>
    void insert(I, Args&&...) = delete;
    template <std::integral I>
    auto line_state(I) const = delete;
    template <std::integral I, typename... Args>
    auto upgrade_line_state(I, Args&&...) = delete;
    template <std::integral I, typename... Args>
    auto probe_line(I, Args&&...) = delete;

    [[nodiscard]] auto last_accessed_set() const -> uint32_t { return last_accessed_set_; }
    [[nodiscard]] auto last_access_was_hit() const -> bool { return last_access_was_hit_; }
    [[nodiscard]] auto last_hit_way() const -> uint32_t { return last_hit_way_; }

   protected:
    alignas(64) std::array<CacheLine, kNumLines> lines_{};
    uint64_t access_tick_ = 0;
    uint64_t hits_ = 0;
    uint64_t misses_ = 0;
    uint64_t replacements_ = 0;
    uint32_t last_replaced_set_ = 0xFFFFFFFF;
    uint32_t last_replaced_way_ = 0xFFFFFFFF;
    simrv::memory::CacheLineTag last_evicted_tag_ = simrv::memory::CacheLineTag::invalid();
    simrv::memory::CacheLineTag last_inserted_tag_ = simrv::memory::CacheLineTag::invalid();
    std::optional<EvictedLine> last_eviction_;
    mutable uint32_t last_accessed_set_ = 0xFFFFFFFF;
    mutable bool last_access_was_hit_ = false;
    mutable uint32_t last_hit_way_ = 0xFFFFFFFF;
    uint32_t active_lines_ = kNumLines;
    uint32_t active_ways_ = kWays;
    uint32_t active_sets_ = kNumSets;
    uint32_t active_line_bytes_ = LineBytes;
    uint32_t active_line_shift_ = kLineShift;
    uint32_t active_line_mask_ = LineBytes - 1u;
    simrv::memory::CacheIndexingMode indexing_mode_ = simrv::memory::CacheIndexingMode::Pipt;

    [[nodiscard]] auto has_vipt_synonyms() const noexcept -> bool {
        return static_cast<uint64_t>(active_sets_) * active_line_bytes_ > 4096ULL;
    }

    template <typename Fn>
    void for_each_vipt_candidate_set(simrv::xlen::PhysAddr paddr, Fn&& fn) const {
        const uint32_t page_sets = 4096u / active_line_bytes_;
        const uint32_t base_set =
            static_cast<uint32_t>((paddr.raw() >> active_line_shift_) & (page_sets - 1u));
        const uint32_t num_colors = active_sets_ / page_sets;
        for (uint32_t c = 0; c < num_colors; ++c) {
            fn(base_set | (c * page_sets));
        }
    }

    [[nodiscard]] auto relocate_vipt_synonyms(
        simrv::memory::CacheLineTag tag, uint32_t keep_set_idx,
        std::array<simrv::xlen::Byte, kLineBytes>& out_dirty_data) -> bool {
        bool preserved_dirty = false;
        const uint32_t page_sets = 4096u / active_line_bytes_;
        const uint32_t base_set = keep_set_idx & (page_sets - 1u);
        const uint32_t num_colors = active_sets_ / page_sets;
        for (uint32_t c = 0; c < num_colors; ++c) {
            const uint32_t s = base_set | (c * page_sets);
            if (s == keep_set_idx) continue;
            auto* line_ptr = &lines_[s * active_ways_];
            for (uint32_t w = 0; w < active_ways_; ++w) {
                if (line_ptr[w].matches(tag)) {
                    if (line_ptr[w].state == simrv::memory::MesiState::Modified &&
                        !preserved_dirty) {
                        std::memcpy(out_dirty_data.data(), line_ptr[w].data.data(),
                                    active_line_bytes_);
                        preserved_dirty = true;
                    }
                    line_ptr[w].valid = false;
                    line_ptr[w].state = simrv::memory::MesiState::Invalid;
                }
            }
        }
        return preserved_dirty;
    }

    [[nodiscard]] auto get_set_index(simrv::xlen::PhysAddr addr) const
        -> simrv::memory::CacheSetIndex {
        return static_cast<simrv::memory::CacheSetIndex>((addr.raw() >> active_line_shift_) &
                                                         (active_sets_ - 1u));
    }

    [[nodiscard]] auto get_set_index(simrv::xlen::VirtAddr vaddr, simrv::xlen::PhysAddr paddr) const
        -> simrv::memory::CacheSetIndex {
        const auto addr = is_vipt_indexing() ? vaddr.raw() : paddr.raw();
        return static_cast<simrv::memory::CacheSetIndex>((addr >> active_line_shift_) &
                                                         (active_sets_ - 1u));
    }

    [[nodiscard]] constexpr auto get_tag(simrv::xlen::PhysAddr addr) const
        -> simrv::memory::CacheTag {
        return simrv::xlen::PhysAddr{addr.raw() &
                                     ~static_cast<simrv::xlen::Address>(active_line_mask_)};
    }

    [[nodiscard]] constexpr auto get_phys_line_tag(simrv::xlen::PhysAddr addr) const
        -> simrv::memory::CacheLineTag {
        return simrv::memory::CacheLineTag::from_phys(get_tag(addr));
    }

    [[nodiscard]] constexpr auto get_access_tag(simrv::xlen::VirtAddr vaddr,
                                                simrv::xlen::PhysAddr paddr) const
        -> simrv::memory::CacheLineTag {
        if (is_vivt_tagging()) {
            return simrv::memory::CacheLineTag::from_virt(
                vaddr & ~static_cast<simrv::xlen::Address>(active_line_mask_));
        }
        return get_phys_line_tag(paddr);
    }

    [[nodiscard]] auto find_vivt_physical_line(simrv::xlen::PhysAddr paddr)
        -> std::pair<uint32_t, CacheLine*> {
        const auto physical_line = paddr & ~static_cast<simrv::xlen::Address>(active_line_mask_);
        for (uint32_t set_idx = 0; set_idx < active_sets_; ++set_idx) {
            auto* line_ptr = &lines_[set_idx * active_ways_];
            for (uint32_t way = 0; way < active_ways_; ++way) {
                auto& cache_line = line_ptr[way];
                if (cache_line.valid && cache_line.physical_line == physical_line) {
                    return {set_idx, &cache_line};
                }
            }
        }
        return {0xFFFFFFFF, nullptr};
    }

    [[nodiscard]] auto find_line_for_access(simrv::xlen::VirtAddr vaddr,
                                            simrv::xlen::PhysAddr paddr)
        -> std::tuple<uint32_t, uint32_t, CacheLine*> {
        uint32_t set_idx = get_set_index(vaddr, paddr);
        const auto tag = get_access_tag(vaddr, paddr);
        last_accessed_set_ = set_idx;
        auto [w, cache_line] = find_matching_line(set_idx, tag);
        if (is_vivt_tagging()) {
            const auto physical_line =
                paddr & ~static_cast<simrv::xlen::Address>(active_line_mask_);
            if (cache_line != nullptr && cache_line->physical_line != physical_line) {
                cache_line = nullptr;
                w = 0xFFFFFFFF;
            }
            if (cache_line == nullptr) {
                const auto [alias_set, alias_line] = find_vivt_physical_line(paddr);
                if (alias_line != nullptr) {
                    set_idx = alias_set;
                    cache_line = alias_line;
                    w = static_cast<uint32_t>(alias_line - &lines_[alias_set * active_ways_]);
                    last_accessed_set_ = set_idx;
                }
            }
        }
        return {set_idx, w, cache_line};
    }
};

}  // namespace simrv::cache
